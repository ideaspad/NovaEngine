#pragma once

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "commands/command_encoder.hpp"
#include "core/render_pipeline.hpp"
#include "device/device_base.hpp"
#include "draw_types.hpp"
#include "gpu_shaders.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sync/tracker.hpp"
#include "ui_system.hpp"

namespace nova::wire03_rendergraph_2d {

inline constexpr uint32_t kWidth = 256u;
inline constexpr uint32_t kHeight = 256u;
inline constexpr uint32_t kImageBytes = kWidth * kHeight * 4u;
inline constexpr uint32_t kCaptureCount = 2u; // 0=reference, 1=retry

inline uint8_t gImages[kCaptureCount][kImageBytes]{};
inline HeapAllocator gHeap;

struct SubmitAuditStats {
    uint32_t submitCalls = 0u;
    uint32_t writeBufferCalls = 0u;
    uint32_t gpuCommands = 0u;
    uint32_t renderPasses = 0u;
    uint32_t barriers = 0u;
    uint32_t setScissorCount = 0u;
    uint32_t drawCount = 0u;
    uint32_t drawIndexedCount = 0u;
};

// Pass-through rhi::IDevice audit proxy wrapping the real GPU device (WebGL2Device).
class SubmitAuditDevice final : public rhi::IDevice {
public:
    explicit SubmitAuditDevice(rhi::IDevice& target) noexcept : m_target(target) {}

    void ResetStats() noexcept { m_stats = SubmitAuditStats{}; }
    void SetFailOnSubmitAttempt(uint32_t attemptNumber, ErrorCode code = ErrorCode::InternalError) noexcept {
        m_failAttemptNumber = attemptNumber;
        m_failCode = code;
        m_submitAttempts = 0u;
    }
    void ClearSubmitFailureInjection() noexcept {
        m_failAttemptNumber = 0u;
        m_submitAttempts = 0u;
    }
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

    Result<rhi::BufferHandle> CreateBuffer(const rhi::BufferDesc& desc) override { return m_target.CreateBuffer(desc); }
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
    Result<rhi::FenceHandle> CreateFence(rhi::u64 initialValue = 0) override { return m_target.CreateFence(initialValue); }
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
    Result<void> DestroyTextureView(rhi::TextureViewHandle handle) override { return m_target.DestroyTextureView(handle); }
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
        m_stats.writeBufferCalls += 1u;
        return m_target.WriteBuffer(buffer, offset, data);
    }
    Result<rhi::SubmissionToken> Submit(const rhi::CommandBuffer& commandBuffer) override {
        m_submitAttempts += 1u;
        if (m_failAttemptNumber != 0u && m_submitAttempts == m_failAttemptNumber) {
            return Result<rhi::SubmissionToken>::Failure(
                Error{m_failCode, StringView("Wire03.SubmitAudit"), StringView("injected segmented submit failure"),
                      m_submitAttempts});
        }
        const Result<rhi::SubmissionToken> res = m_target.Submit(commandBuffer);
        if (res.IsOk()) {
            m_stats.submitCalls += 1u;
            m_stats.gpuCommands += commandBuffer.CommandCount();
            m_stats.barriers += static_cast<uint32_t>(commandBuffer.Barriers().Size());
            rhi::CommandStreamReader reader = commandBuffer.Reader();
            rhi::CommandRecordView rec{};
            while (reader.Next(rec)) {
                switch (rec.op) {
                    case rhi::CommandOp::BeginRenderPass: m_stats.renderPasses += 1u; break;
                    case rhi::CommandOp::SetScissor: m_stats.setScissorCount += 1u; break;
                    case rhi::CommandOp::Draw: m_stats.drawCount += 1u; break;
                    case rhi::CommandOp::DrawIndexed: m_stats.drawIndexedCount += 1u; break;
                    default: break;
                }
            }
        }
        return res;
    }
    bool IsComplete(rhi::SubmissionToken token) const noexcept override { return m_target.IsComplete(token); }
    Result<void> WaitIdle() override { return m_target.WaitIdle(); }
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
    uint32_t m_submitAttempts = 0u;
    uint32_t m_failAttemptNumber = 0u;
    ErrorCode m_failCode = ErrorCode::InternalError;
};

// Replays Batcher2D::SubmitToDevice encoded chunks directly into the RenderPipeline's
// shared CommandEncoder and stages buffer writes until the entire RenderGraph validates,
// guaranteeing 0 GPU submits / 0 GPU commands / 0 WriteBuffers when any pass declaration fails.
class GraphEncoderDevice final : public rhi::IDevice {
public:
    struct StagedWrite {
        rhi::BufferHandle buffer{};
        rhi::u64 offset = 0u;
        Array<uint8_t> bytes;
    };

    GraphEncoderDevice(rhi::IDevice& target, rhi::CommandEncoder& encoder, AllocatorContext alloc) noexcept
        : m_target(target), m_encoder(encoder), m_alloc(alloc), m_staged(alloc) {}

    [[nodiscard]] Result<void> FlushStagedWrites(rhi::IDevice& dst) noexcept {
        for (size_t i = 0; i < m_staged.Size(); ++i) {
            const StagedWrite& w = *m_staged.TryGet(i);
            const Result<void> r = dst.WriteBuffer(w.buffer, w.offset, w.bytes.AsSpan());
            if (r.IsErr()) {
                return r;
            }
        }
        return Result<void>::Success();
    }

    void ClearStagedWrites() noexcept { m_staged.Clear(); }
    [[nodiscard]] uint32_t ReplayedChunks() const noexcept { return m_replayedChunks; }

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

    Result<rhi::BufferHandle> CreateBuffer(const rhi::BufferDesc& desc) override { return m_target.CreateBuffer(desc); }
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
    Result<rhi::FenceHandle> CreateFence(rhi::u64 initialValue = 0) override { return m_target.CreateFence(initialValue); }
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
    Result<void> DestroyTextureView(rhi::TextureViewHandle handle) override { return m_target.DestroyTextureView(handle); }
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
        const Result<rhi::NormalizedBufferDesc> desc = m_target.GetBufferDesc(buffer);
        if (desc.IsErr()) {
            return desc.GetError();
        }
        if (offset > desc.Value().size || data.Size() > desc.Value().size - offset) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Wire03.GraphEncoder"), StringView("write out of bounds"), 0});
        }
        StagedWrite entry;
        entry.buffer = buffer;
        entry.offset = offset;
        entry.bytes = Array<uint8_t>(m_alloc);
        if (data.Size() > 0u) {
            if (!entry.bytes.Reserve(data.Size())) {
                return Result<void>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("Wire03.GraphEncoder"), StringView("staging oom"), 1});
            }
            for (size_t i = 0; i < data.Size(); ++i) {
                (void)entry.bytes.TryPushBack(data[i]);
            }
        }
        if (!m_staged.Reserve(m_staged.Size() + 1u) ||
            !m_staged.TryPushBack(static_cast<StagedWrite&&>(entry))) {
            return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Wire03.GraphEncoder"), StringView("staging list oom"), 2});
        }
        return Result<void>::Success();
    }

    Result<rhi::SubmissionToken> Submit(const rhi::CommandBuffer& commandBuffer) override {
        rhi::CommandStreamReader reader = commandBuffer.Reader();
        rhi::CommandRecordView rec{};
        while (reader.Next(rec)) {
            Result<void> step = Result<void>::Success();
            switch (rec.op) {
                case rhi::CommandOp::BeginRenderPass: {
                    const auto* p = rec.TryAs<rhi::CommandBeginRenderPassPayload>();
                    if (p == nullptr) {
                        return Result<rhi::SubmissionToken>::Failure(
                            Error{ErrorCode::InternalError, StringView("Wire03.GraphEncoder"),
                                  StringView("bad BeginRenderPass payload"), 0});
                    }
                    rhi::RenderPassDesc desc{};
                    desc.colorAttachments =
                        Span<const rhi::RenderPassColorAttachment>(p->colorAttachments, p->colorCount);
                    desc.depthStencil = p->hasDepth != 0u ? &p->depthAttachment : nullptr;
                    step = m_encoder.BeginRenderPass(desc);
                    break;
                }
                case rhi::CommandOp::EndRenderPass:
                    step = m_encoder.EndRenderPass();
                    break;
                case rhi::CommandOp::SetPipeline:
                    step = m_encoder.SetPipeline(rec.TryAs<rhi::CommandSetPipelinePayload>()->pipeline);
                    break;
                case rhi::CommandOp::SetBindGroup: {
                    const auto* p = rec.TryAs<rhi::CommandSetBindGroupPayload>();
                    rhi::u32 offsets[rhi::kMaxDynamicOffsets]{};
                    const rhi::u32 count =
                        p->dynamicOffsetCount <= rhi::kMaxDynamicOffsets ? p->dynamicOffsetCount : rhi::kMaxDynamicOffsets;
                    for (rhi::u32 i = 0; i < count; ++i) {
                        offsets[i] = static_cast<rhi::u32>(p->dynamicOffsets[i]);
                    }
                    step = m_encoder.SetBindGroup(p->group, p->bindGroup, Span<const rhi::u32>(offsets, count));
                    break;
                }
                case rhi::CommandOp::SetVertexBuffer: {
                    const auto* p = rec.TryAs<rhi::CommandSetVertexBufferPayload>();
                    step = m_encoder.SetVertexBuffer(p->slot, p->buffer, p->offset);
                    break;
                }
                case rhi::CommandOp::SetIndexBuffer: {
                    const auto* p = rec.TryAs<rhi::CommandSetIndexBufferPayload>();
                    step = m_encoder.SetIndexBuffer(p->buffer, p->format, p->offset);
                    break;
                }
                case rhi::CommandOp::SetViewport:
                    step = m_encoder.SetViewport(rec.TryAs<rhi::CommandSetViewportPayload>()->viewport);
                    break;
                case rhi::CommandOp::SetScissor:
                    step = m_encoder.SetScissor(rec.TryAs<rhi::CommandSetScissorPayload>()->scissor);
                    break;
                case rhi::CommandOp::Draw: {
                    const auto* p = rec.TryAs<rhi::CommandDrawPayload>();
                    step = m_encoder.Draw(p->vertexCount, p->instanceCount, p->firstVertex, p->firstInstance);
                    break;
                }
                case rhi::CommandOp::Barriers: {
                    const auto* p = rec.TryAs<rhi::CommandBarriersPayload>();
                    const Span<const rhi::Barrier> allBarriers = commandBuffer.Barriers();
                    if (p == nullptr || static_cast<size_t>(p->first) > allBarriers.Size() ||
                        static_cast<size_t>(p->count) > allBarriers.Size() - static_cast<size_t>(p->first)) {
                        step = Result<void>::Failure(
                            Error{ErrorCode::InternalError, StringView("Wire03.GraphEncoder"),
                                  StringView("bad Barriers payload"), 0});
                    } else if (p->count > 0u) {
                        step = m_encoder.RecordBarriers(allBarriers.Subspan(p->first, p->count));
                    }
                    break;
                }
                case rhi::CommandOp::DrawIndexed: {
                    const auto* p = rec.TryAs<rhi::CommandDrawIndexedPayload>();
                    step = m_encoder.DrawIndexed(p->indexCount, p->instanceCount, p->firstIndex, p->baseVertex,
                                                 p->firstInstance);
                    break;
                }
                default:
                    step = Result<void>::Failure(
                        Error{ErrorCode::UnsupportedPlatform, StringView("Wire03.GraphEncoder"),
                              StringView("unexpected command op during pass replay"), 0});
                    break;
            }
            if (step.IsErr()) {
                return Result<rhi::SubmissionToken>::Failure(step.GetError());
            }
        }
        m_replayedChunks += 1u;
        return Result<rhi::SubmissionToken>::Success(rhi::SubmissionToken{m_replayedChunks, m_target.GetEpoch()});
    }

    bool IsComplete(rhi::SubmissionToken token) const noexcept override { return m_target.IsComplete(token); }
    Result<void> WaitIdle() override { return Result<void>::Success(); }
    void Poll() noexcept override {}
    void CollectGarbage() noexcept override {}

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
    rhi::CommandEncoder& m_encoder;
    AllocatorContext m_alloc{};
    Array<StagedWrite> m_staged;
    uint32_t m_replayedChunks = 0u;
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

inline const char* LayoutName(rhi::ResourceLayout layout) noexcept {
    switch (layout) {
        case rhi::ResourceLayout::Undefined: return "Undefined";
        case rhi::ResourceLayout::General: return "General";
        case rhi::ResourceLayout::ShaderReadOnly: return "ShaderReadOnly";
        case rhi::ResourceLayout::ColorAttachment: return "ColorAttachment";
        case rhi::ResourceLayout::DepthStencilAttachment: return "DepthStencilAttachment";
        case rhi::ResourceLayout::DepthStencilReadOnly: return "DepthStencilReadOnly";
        case rhi::ResourceLayout::CopySrc: return "CopySrc";
        case rhi::ResourceLayout::CopyDst: return "CopyDst";
        case rhi::ResourceLayout::Present: return "Present";
    }
    return "Unknown";
}

inline Result<void> UploadTextureData(rhi::IDevice& device, AllocatorContext alloc, rhi::TextureHandle texture,
                                      uint32_t width, uint32_t height, Span<const uint8_t> pixels) noexcept {
    rhi::BufferDesc bd{};
    bd.label = StringView("Wire03.TexUpload");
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
                    if (step.IsOk()) {
                        (void)device.GetUploadRing().CollectCompleted(sub.Value());
                    }
                }
            }
        } else {
            enc.Abort();
        }
    }
    const Result<void> destroyed = device.DestroyBuffer(staging);
    const Result<void> waited = device.WaitIdle();
    device.CollectGarbage();
    if (step.IsErr()) {
        return step;
    }
    if (destroyed.IsErr()) {
        return destroyed;
    }
    return waited;
}

inline Result<void> MarkTextureCopyDstInTracker(rhi::IDevice& device, rhi::ResourceStateTracker& tracker,
                                                rhi::TextureHandle texture, uint64_t& scopeId) noexcept {
    if (tracker.HasResource(rhi::ResourceKind::Texture, texture.value)) {
        return Result<void>::Success();
    }
    const Result<rhi::NormalizedTextureDesc> desc = device.GetTextureDesc(texture);
    if (desc.IsErr()) {
        return desc.GetError();
    }
    Result<void> step = tracker.RegisterTexture(texture.value, desc.Value());
    if (step.IsErr() && step.Code() != ErrorCode::AlreadyExists) {
        return step;
    }
    step = tracker.BeginScope(++scopeId);
    if (step.IsOk()) {
        const rhi::ResourceUse uploadUse = rhi::MakeTextureUse(
            texture.value, 0u, 1u, 0u, 1u, rhi::TextureAspect::Color, rhi::PipelineStage::Transfer,
            rhi::AccessFlags::TransferWrite, rhi::ResourceLayout::CopyDst, true, false, true, true, false);
        step = tracker.RecordUse(uploadUse);
    }
    if (step.IsOk()) {
        step = tracker.EndScope();
    }
    if (step.IsOk()) {
        tracker.CommitSubmission();
    } else {
        tracker.AbortSubmission();
    }
    return step;
}

inline Result<void> MarkTextureCopySrcInTracker(rhi::ResourceStateTracker& tracker, rhi::TextureHandle texture,
                                                uint64_t& scopeId) noexcept {
    Result<void> step = tracker.BeginScope(++scopeId);
    if (step.IsOk()) {
        const rhi::ResourceUse readUse = rhi::MakeTextureUse(
            texture.value, 0u, 1u, 0u, 1u, rhi::TextureAspect::Color, rhi::PipelineStage::Transfer,
            rhi::AccessFlags::TransferRead, rhi::ResourceLayout::CopySrc, false, true, false, false, false);
        step = tracker.RecordUse(readUse);
    }
    if (step.IsOk()) {
        step = tracker.EndScope();
    }
    if (step.IsOk()) {
        tracker.CommitSubmission();
    } else {
        tracker.AbortSubmission();
    }
    return step;
}

inline Result<void> MarkBufferValidInTracker(rhi::IDevice& device, rhi::ResourceStateTracker& tracker,
                                             rhi::BufferHandle buffer, uint64_t& scopeId) noexcept {
    const Result<rhi::NormalizedBufferDesc> desc = device.GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return desc.GetError();
    }
    if (!tracker.HasResource(rhi::ResourceKind::Buffer, buffer.value)) {
        const Result<void> reg = tracker.RegisterBuffer(buffer.value, desc.Value().size);
        if (reg.IsErr() && reg.Code() != ErrorCode::AlreadyExists) {
            return reg;
        }
    }
    Result<void> step = tracker.BeginScope(++scopeId);
    if (step.IsOk()) {
        const rhi::ResourceUse writeUse = rhi::MakeBufferUse(
            buffer.value, 0u, 0u, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
            rhi::ResourceLayout::Undefined, true, false, true, true);
        step = tracker.RecordUse(writeUse);
    }
    if (step.IsOk()) {
        step = tracker.EndScope();
    }
    if (step.IsOk()) {
        tracker.CommitSubmission();
    } else {
        tracker.AbortSubmission();
    }
    return step;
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
                const bool chk = (((x / 12u) + (y / 12u)) & 1u) == 0u;
                r = chk ? 220u : 248u;
                g = chk ? 48u : 200u;
                b = chk ? 56u : 48u;
            } else if (x >= 48u && y < 48u) {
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
                const bool band = (((y - 48u) / 6u) & 1u) == 0u;
                r = band ? 48u : 112u;
                g = band ? 104u : 232u;
                b = band ? 240u : 255u;
            } else {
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
//   Left 48x48  [0..48): semi-transparent framed emblem with alpha=0 cutouts, alpha=160 magenta cross,
//                        alpha=128 violet body, alpha=255 gold border.
//   Right 48x48 [48..96): crisp white "W3" glyph on alpha=0 background.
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
                const bool wL = (lx >= 4u && lx < 8u && y >= 8u && y < 40u);
                const bool wM = (lx >= 11u && lx < 15u && y >= 22u && y < 40u);
                const bool wR = (lx >= 18u && lx < 22u && y >= 8u && y < 40u);
                const bool wBot = (lx >= 4u && lx < 22u && y >= 35u && y < 40u);
                const bool tTop = (lx >= 26u && lx < 44u && y >= 8u && y < 13u);
                const bool tMid = (lx >= 28u && lx < 44u && y >= 21u && y < 26u);
                const bool tBot = (lx >= 26u && lx < 44u && y >= 35u && y < 40u);
                const bool tR = (lx >= 39u && lx < 44u && y >= 8u && y < 40u);
                if (wL || wM || wR || wBot || tTop || tMid || tBot || tR) {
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

struct PassGpuBuffers {
    rhi::BufferHandle instanceBuf{};
    rhi::BufferHandle meshVertBuf{};
    rhi::BufferHandle meshIdx16Buf{};
    rhi::BufferHandle meshIdx32Buf{};

    Result<void> Create(rhi::IDevice& dev, const char* prefix) noexcept {
        auto makeBuf = [&](const char* suffix, rhi::BufferUsage usage, uint64_t size,
                           rhi::BufferHandle& out) -> Result<void> {
            char label[64];
            snprintf(label, sizeof(label), "%s.%s", prefix, suffix);
            rhi::BufferDesc bd{};
            bd.label = StringView(label);
            bd.usage = usage | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = size;
            return TakeHandle(dev.CreateBuffer(bd), out);
        };
        Result<void> step = makeBuf("Inst", rhi::BufferUsage::Vertex, 16u * 1024u, instanceBuf);
        if (step.IsOk()) {
            step = makeBuf("Vert", rhi::BufferUsage::Vertex, 64u * 1024u, meshVertBuf);
        }
        if (step.IsOk()) {
            step = makeBuf("Idx16", rhi::BufferUsage::Index, 32u * 1024u, meshIdx16Buf);
        }
        if (step.IsOk()) {
            step = makeBuf("Idx32", rhi::BufferUsage::Index, 32u * 1024u, meshIdx32Buf);
        }
        return step;
    }

    Result<void> Release(rhi::IDevice& dev) noexcept {
        Result<void> out = Result<void>::Success();
        auto drop = [&](rhi::BufferHandle& h) {
            if (h.IsValid()) {
                const Result<void> r = dev.DestroyBuffer(h);
                if (out.IsOk() && r.IsErr()) {
                    out = r;
                }
                h = {};
            }
        };
        drop(meshIdx32Buf);
        drop(meshIdx16Buf);
        drop(meshVertBuf);
        drop(instanceBuf);
        return out;
    }
};

struct UiTexBindingEntry {
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    rhi::BindGroupHandle bindGroup{};
};

struct SceneResources {
    rhi::IDevice* device = nullptr;
    rhi::TextureHandle sceneRtTex{};
    rhi::TextureViewHandle sceneRtView{};
    rhi::TextureHandle uninitSceneRtTex{};
    rhi::TextureViewHandle uninitSceneRtView{};
    rhi::TextureHandle finalRtTex{};
    rhi::TextureViewHandle finalRtView{};
    rhi::TextureHandle atlasATex{};
    rhi::TextureViewHandle atlasAView{};
    rhi::TextureHandle atlasBTex{};
    rhi::TextureViewHandle atlasBView{};
    rhi::SamplerHandle nearestSampler{};
    rhi::ShaderModuleHandle quadVs{};
    rhi::ShaderModuleHandle quadFs{};
    rhi::ShaderModuleHandle meshVs{};
    rhi::ShaderModuleHandle meshFs{};
    rhi::BindGroupLayoutHandle quadBgl{};
    rhi::BindGroupLayoutHandle meshBgl{};
    rhi::PipelineLayoutHandle quadPl{};
    rhi::PipelineLayoutHandle meshPl{};
    rhi::RenderPipelineHandle quadAlphaPipeline{};
    rhi::RenderPipelineHandle meshAlphaPipeline{};
    rhi::RenderPipelineHandle meshUiPremulPipeline{};
    rhi::BindGroupHandle bgQuadAB{};
    rhi::BindGroupHandle bgQuadBB{};
    rhi::BindGroupHandle bgQuadSceneB{};
    rhi::BindGroupHandle bgMeshA{};
    rhi::BindGroupHandle bgMeshB{};
    rhi::BindGroupHandle bgMeshScene{};
    rhi::BindGroupHandle bgMeshUninitScene{};
    PassGpuBuffers pass1Bufs{};
    PassGpuBuffers pass2Bufs{};
    PassGpuBuffers pass3Bufs{};
    Array<UiTexBindingEntry> uiBindings;

    Result<void> Create(rhi::IDevice& dev, AllocatorContext alloc) noexcept {
        device = &dev;
        uiBindings = Array<UiTexBindingEntry>(alloc);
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

        // Offscreen scene_rt (written in Pass 1, sampled in Pass 2) & final_rt (written in Pass 2, loaded+written in Pass 3).
        step = makeTex("Wire03.SceneRT", kWidth, kHeight,
                       rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc,
                       sceneRtTex, sceneRtView);
        if (step.IsOk()) {
            step = makeTex("Wire03.UninitSceneRT", kWidth, kHeight,
                           rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                           uninitSceneRtTex, uninitSceneRtView);
        }
        if (step.IsOk()) {
            step = makeTex("Wire03.FinalRT", kWidth, kHeight,
                           rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc,
                           finalRtTex, finalRtView);
        }
        if (step.IsOk()) {
            step = makeTex("Wire03.AtlasA", 96u, 96u, rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                           atlasATex, atlasAView);
        }
        if (step.IsOk()) {
            step = makeTex("Wire03.AtlasB", 96u, 48u, rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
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
            sd.label = StringView("Wire03.Nearest");
            sd.magFilter = rhi::FilterMode::Nearest;
            sd.minFilter = rhi::FilterMode::Nearest;
            sd.mipmapFilter = rhi::FilterMode::Nearest;
            step = TakeHandle(dev.CreateSampler(sd), nearestSampler);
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
                dev.CreateBindGroupLayout({StringView("Wire03.QuadBGL"), 0u,
                                           Span<const rhi::BindingLayoutEntry>(quadEntries, 4u)}),
                quadBgl);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry meshEntries[2] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Wire03.MeshBGL"), 0u,
                                           Span<const rhi::BindingLayoutEntry>(meshEntries, 2u)}),
                meshBgl);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreatePipelineLayout({StringView("Wire03.QuadPL"),
                                          Span<const rhi::BindGroupLayoutHandle>(&quadBgl, 1u)}),
                quadPl);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreatePipelineLayout({StringView("Wire03.MeshPL"),
                                          Span<const rhi::BindGroupLayoutHandle>(&meshBgl, 1u)}),
                meshPl);
        }

        const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
        const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);
        if (step.IsOk()) {
            step = render::ValidateInstance2DLayout(instSpec.Desc(), 0u);
        }
        if (step.IsOk()) {
            step = render::ValidateVertex2DLayout(meshSpec.Desc(), 0u);
        }

        rhi::ColorTargetState alphaBlend{};
        alphaBlend.format = rhi::Format::RGBA8Unorm;
        alphaBlend.writeMask = 0x0Fu;
        alphaBlend.blend.enabled = true;
        alphaBlend.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        alphaBlend.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        rhi::ColorTargetState premulBlend{};
        premulBlend.format = rhi::Format::RGBA8Unorm;
        premulBlend.writeMask = 0x0Fu;
        premulBlend.blend.enabled = true;
        premulBlend.blend.color = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        premulBlend.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        if (step.IsOk()) {
            rhi::RenderPipelineDesc rpd{};
            rpd.label = StringView("Wire03.QuadAlphaPipeline");
            rpd.layout = quadPl;
            rpd.vertexShader = quadVs;
            rpd.fragmentShader = quadFs;
            rpd.vertexLayout = instSpec.Desc();
            rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = rhi::CullMode::None;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&alphaBlend, 1u);
            step = TakeHandle(dev.CreateRenderPipeline(rpd), quadAlphaPipeline);
        }
        if (step.IsOk()) {
            rhi::RenderPipelineDesc rpd{};
            rpd.label = StringView("Wire03.MeshAlphaPipeline");
            rpd.layout = meshPl;
            rpd.vertexShader = meshVs;
            rpd.fragmentShader = meshFs;
            rpd.vertexLayout = meshSpec.Desc();
            rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = rhi::CullMode::None;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&alphaBlend, 1u);
            step = TakeHandle(dev.CreateRenderPipeline(rpd), meshAlphaPipeline);
        }
        if (step.IsOk()) {
            rhi::RenderPipelineDesc rpd{};
            rpd.label = StringView("Wire03.MeshUiPremulPipeline");
            rpd.layout = meshPl;
            rpd.vertexShader = meshVs;
            rpd.fragmentShader = meshFs;
            rpd.vertexLayout = meshSpec.Desc();
            rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = rhi::CullMode::None;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&premulBlend, 1u);
            step = TakeHandle(dev.CreateRenderPipeline(rpd), meshUiPremulPipeline);
        }

        if (step.IsOk()) {
            step = pass1Bufs.Create(dev, "Wire03.P1");
        }
        if (step.IsOk()) {
            step = pass2Bufs.Create(dev, "Wire03.P2");
        }
        if (step.IsOk()) {
            step = pass3Bufs.Create(dev, "Wire03.P3");
        }

        auto makeQuadBg = [&](const char* label, rhi::TextureViewHandle v0, rhi::TextureViewHandle v1,
                              rhi::BindGroupHandle& out) -> Result<void> {
            const rhi::BindGroupEntry entries[4] = {
                {0u, rhi::BindGroupResource::FromTextureView(v0)},
                {1u, rhi::BindGroupResource::FromTextureView(v1)},
                {2u, rhi::BindGroupResource::FromSampler(nearestSampler)},
                {3u, rhi::BindGroupResource::FromSampler(nearestSampler)},
            };
            return TakeHandle(dev.CreateBindGroup({StringView(label), quadBgl,
                                                   Span<const rhi::BindGroupEntry>(entries, 4u)}),
                              out);
        };
        auto makeMeshBg = [&](const char* label, rhi::TextureViewHandle v0,
                              rhi::BindGroupHandle& out) -> Result<void> {
            const rhi::BindGroupEntry entries[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(v0)},
                {1u, rhi::BindGroupResource::FromSampler(nearestSampler)},
            };
            return TakeHandle(dev.CreateBindGroup({StringView(label), meshBgl,
                                                   Span<const rhi::BindGroupEntry>(entries, 2u)}),
                              out);
        };

        if (step.IsOk()) {
            step = makeQuadBg("Wire03.BG.QuadAB", atlasAView, atlasBView, bgQuadAB);
        }
        if (step.IsOk()) {
            step = makeQuadBg("Wire03.BG.QuadBB", atlasBView, atlasAView, bgQuadBB);
        }
        if (step.IsOk()) {
            step = makeQuadBg("Wire03.BG.QuadSceneB", sceneRtView, atlasBView, bgQuadSceneB);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Wire03.BG.MeshA", atlasAView, bgMeshA);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Wire03.BG.MeshB", atlasBView, bgMeshB);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Wire03.BG.MeshScene", sceneRtView, bgMeshScene);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Wire03.BG.MeshUninitScene", uninitSceneRtView, bgMeshUninitScene);
        }
        return step;
    }

    Result<void> DestroySceneRtAndDependentBindGroups() noexcept {
        if (device == nullptr) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03.SceneResources"),
                                               StringView("device null"), 0});
        }
        Result<void> out = Result<void>::Success();
        auto keep = [&](Result<void> r) {
            if (out.IsOk() && r.IsErr()) {
                out = r;
            }
        };
        if (bgMeshScene.IsValid()) {
            keep(device->DestroyBindGroup(bgMeshScene));
            bgMeshScene = {};
        }
        if (bgQuadSceneB.IsValid()) {
            keep(device->DestroyBindGroup(bgQuadSceneB));
            bgQuadSceneB = {};
        }
        if (sceneRtView.IsValid()) {
            keep(device->DestroyTextureView(sceneRtView));
            sceneRtView = {};
        }
        if (sceneRtTex.IsValid()) {
            keep(device->DestroyTexture(sceneRtTex));
            // Deliberately retain sceneRtTex value in caller's old handle if needed; clear owned handle after destroy.
            sceneRtTex = {};
        }
        keep(device->WaitIdle());
        device->CollectGarbage();
        return out;
    }

    Result<void> RecreateSceneRtAndDependentBindGroups() noexcept {
        if (device == nullptr) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03.SceneResources"),
                                               StringView("device null"), 0});
        }
        rhi::TextureDesc td{};
        td.label = StringView("Wire03.SceneRT.Rebuilt");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{kWidth, kHeight, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
        Result<void> step = TakeHandle(device->CreateTexture(td), sceneRtTex);
        if (step.IsOk()) {
            rhi::TextureViewDesc tvd{};
            tvd.label = StringView("Wire03.SceneRT.RebuiltView");
            step = TakeHandle(device->CreateTextureView(sceneRtTex, tvd), sceneRtView);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry qEntries[4] = {
                {0u, rhi::BindGroupResource::FromTextureView(sceneRtView)},
                {1u, rhi::BindGroupResource::FromTextureView(atlasBView)},
                {2u, rhi::BindGroupResource::FromSampler(nearestSampler)},
                {3u, rhi::BindGroupResource::FromSampler(nearestSampler)},
            };
            step = TakeHandle(device->CreateBindGroup({StringView("Wire03.BG.QuadSceneB.Rebuilt"), quadBgl,
                                                       Span<const rhi::BindGroupEntry>(qEntries, 4u)}),
                              bgQuadSceneB);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry mEntries[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(sceneRtView)},
                {1u, rhi::BindGroupResource::FromSampler(nearestSampler)},
            };
            step = TakeHandle(device->CreateBindGroup({StringView("Wire03.BG.MeshScene.Rebuilt"), meshBgl,
                                                       Span<const rhi::BindGroupEntry>(mEntries, 2u)}),
                              bgMeshScene);
        }
        return step;
    }

    Result<rhi::BindGroupHandle> GetOrCreateUiBindGroup(rhi::TextureHandle tex) noexcept {
        if (!tex.IsValid() || device == nullptr) {
            return Result<rhi::BindGroupHandle>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("Wire03.UiBindings"),
                      StringView("UI mesh requires valid RHI texture handle"), 0});
        }
        for (size_t i = 0; i < uiBindings.Size(); ++i) {
            const UiTexBindingEntry* e = uiBindings.TryGet(i);
            if (e->texture == tex) {
                return Result<rhi::BindGroupHandle>::Success(e->bindGroup);
            }
        }
        UiTexBindingEntry entry{};
        entry.texture = tex;
        rhi::TextureViewDesc tvd{};
        tvd.label = StringView("Wire03.UiTexView");
        Result<void> step = TakeHandle(device->CreateTextureView(tex, tvd), entry.view);
        if (step.IsOk()) {
            const rhi::BindGroupEntry bgEntries[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(entry.view)},
                {1u, rhi::BindGroupResource::FromSampler(nearestSampler)},
            };
            step = TakeHandle(device->CreateBindGroup({StringView("Wire03.BG.UiTex"), meshBgl,
                                                       Span<const rhi::BindGroupEntry>(bgEntries, 2u)}),
                              entry.bindGroup);
        }
        if (step.IsErr()) {
            if (entry.view.IsValid()) {
                (void)device->DestroyTextureView(entry.view);
            }
            return Result<rhi::BindGroupHandle>::Failure(step.GetError());
        }
        if (!uiBindings.Reserve(uiBindings.Size() + 1u) || !uiBindings.TryPushBack(entry)) {
            (void)device->DestroyBindGroup(entry.bindGroup);
            (void)device->DestroyTextureView(entry.view);
            return Result<rhi::BindGroupHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Wire03.UiBindings"), StringView("ui binding cache oom"), 1});
        }
        return Result<rhi::BindGroupHandle>::Success(entry.bindGroup);
    }

    Result<void> ReleaseUiBindings() noexcept {
        if (device == nullptr) {
            return Result<void>::Success();
        }
        Result<void> out = Result<void>::Success();
        auto keep = [&](Result<void> r) {
            if (out.IsOk() && r.IsErr()) {
                out = r;
            }
        };
        for (size_t i = 0; i < uiBindings.Size(); ++i) {
            UiTexBindingEntry* e = uiBindings.TryGet(i);
            if (e->bindGroup.IsValid()) {
                keep(device->DestroyBindGroup(e->bindGroup));
            }
            if (e->view.IsValid()) {
                keep(device->DestroyTextureView(e->view));
            }
        }
        uiBindings.Reset();
        keep(device->WaitIdle());
        device->CollectGarbage();
        return out;
    }

    Result<void> Release() noexcept {
        if (device == nullptr) {
            return Result<void>::Success();
        }
        Result<void> out = ReleaseUiBindings();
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
        dropBg(bgMeshUninitScene);
        dropBg(bgMeshScene);
        dropBg(bgMeshB);
        dropBg(bgMeshA);
        dropBg(bgQuadSceneB);
        dropBg(bgQuadBB);
        dropBg(bgQuadAB);

        keep(pass3Bufs.Release(*device));
        keep(pass2Bufs.Release(*device));
        keep(pass1Bufs.Release(*device));

        auto dropPipe = [&](rhi::RenderPipelineHandle& h) {
            if (h.IsValid()) {
                keep(device->DestroyRenderPipeline(h));
                h = {};
            }
        };
        dropPipe(meshUiPremulPipeline);
        dropPipe(meshAlphaPipeline);
        dropPipe(quadAlphaPipeline);
        if (meshPl.IsValid()) {
            keep(device->DestroyPipelineLayout(meshPl));
            meshPl = {};
        }
        if (quadPl.IsValid()) {
            keep(device->DestroyPipelineLayout(quadPl));
            quadPl = {};
        }
        if (meshBgl.IsValid()) {
            keep(device->DestroyBindGroupLayout(meshBgl));
            meshBgl = {};
        }
        if (quadBgl.IsValid()) {
            keep(device->DestroyBindGroupLayout(quadBgl));
            quadBgl = {};
        }
        auto dropShader = [&](rhi::ShaderModuleHandle& h) {
            if (h.IsValid()) {
                keep(device->DestroyShaderModule(h));
                h = {};
            }
        };
        dropShader(meshFs);
        dropShader(meshVs);
        dropShader(quadFs);
        dropShader(quadVs);
        if (nearestSampler.IsValid()) {
            keep(device->DestroySampler(nearestSampler));
            nearestSampler = {};
        }
        auto dropTex = [&](rhi::TextureViewHandle& v, rhi::TextureHandle& t) {
            if (v.IsValid()) {
                keep(device->DestroyTextureView(v));
                v = {};
            }
            if (t.IsValid()) {
                keep(device->DestroyTexture(t));
                t = {};
            }
        };
        dropTex(atlasBView, atlasBTex);
        dropTex(atlasAView, atlasATex);
        dropTex(finalRtView, finalRtTex);
        dropTex(uninitSceneRtView, uninitSceneRtTex);
        dropTex(sceneRtView, sceneRtTex);
        keep(device->WaitIdle());
        device->CollectGarbage();
        device = nullptr;
        return out;
    }
};

inline Result<void> EmitTexturedQuadMesh16(render::Graphics2D& graphics, const SceneResources& res,
                                           rhi::TextureHandle texture, float x, float y, float w, float h, float u0,
                                           float v0, float u1, float v1, uint32_t colorRGBA) noexcept {
    const render::Vertex2D verts[4] = {
        {x, y, colorRGBA, u0, v0},
        {x + w, y, colorRGBA, u1, v0},
        {x + w, y + h, colorRGBA, u1, v1},
        {x, y + h, colorRGBA, u0, v1},
    };
    const uint16_t indices[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    render::Mesh2DData mesh{};
    mesh.vertices = Span<const render::Vertex2D>(verts, 4u);
    mesh.indices16 = Span<const uint16_t>(indices, 6u);
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.texture = texture;
    mesh.sampler = res.nearestSampler;
    mesh.pipeline = res.meshAlphaPipeline;
    mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    mesh.zDepth = 0.5f;
    return graphics.DrawMesh(mesh);
}

// ============================================================================
// Pass 1: SceneOffscreenPass (PassSlot::World2DTransparent)
// Declares write to offscreen scene_rt; draws sprites + transparent primitives
// via formal Graphics2D + Batcher2D::SubmitToDevice.
// ============================================================================
class SceneOffscreenPass final : public render::IRenderPass {
public:
    SceneResources* res = nullptr;
    GraphEncoderDevice* graphDevice = nullptr;
    render::Graphics2D* graphics = nullptr;
    render::Batcher2D* batcher = nullptr;
    bool enabled = true;
    bool omitSceneRtWrite = false;
    bool wrongBufferByteRange = false;
    bool storeDiscardConflict = false;
    bool discardSceneRtStore = false;
    uint64_t overrideSceneRtHandle = 0u;
    uint32_t executeCount = 0u;
    render::BatchSubmitResult lastSubmit{};

    [[nodiscard]] StringView Name() const override { return StringView("SceneOffscreenPass"); }
    [[nodiscard]] render::PassSlot Slot() const override { return render::PassSlot::World2DTransparent; }
    [[nodiscard]] bool IsEnabled(const render::RenderContext&) const override { return enabled; }

    [[nodiscard]] Result<void> DescribeUses(const render::RenderContext&,
                                            render::PassUsageList& out) const override {
        Result<void> step = Result<void>::Success();
        const uint64_t sceneHandle = overrideSceneRtHandle != 0u ? overrideSceneRtHandle : res->sceneRtTex.value;
        if (!omitSceneRtWrite) {
            if (storeDiscardConflict) {
                rhi::ResourceUse badUse = rhi::MakeTextureUse(
                    sceneHandle, 0u, 1u, 0u, 1u, rhi::TextureAspect::Color,
                    rhi::PipelineStage::ColorAttachmentOutput, rhi::AccessFlags::ColorAttachmentWrite,
                    rhi::ResourceLayout::ColorAttachment, true, false, true, true, true);
                step = out.Add(render::PassUsage::FromUse(badUse, true, rhi::LoadOp::Clear, rhi::StoreOp::Store));
            } else {
                const rhi::StoreOp storeOp = discardSceneRtStore ? rhi::StoreOp::Discard : rhi::StoreOp::Store;
                step = out.Add(render::PassUsage::ColorAttachmentClear(sceneHandle, storeOp));
            }
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::SampledTextureRead(res->atlasATex.value));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::SampledTextureRead(res->atlasBTex.value));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass1Bufs.instanceBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass1Bufs.meshVertBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead));
        }
        if (step.IsOk()) {
            const uint64_t idxSize = wrongBufferByteRange ? 4u : 0u;
            step = out.Add(render::PassUsage::BufferRead(
                res->pass1Bufs.meshIdx16Buf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexBufferRead,
                0u, idxSize));
        }
        return step;
    }

    [[nodiscard]] Result<void> Execute(render::RenderContext&) override {
        ++executeCount;
        const Span<const render::DrawBatch2D> batches = batcher->Batches();
        if (batches.Size() == 0u || batches.Size() > 16u) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03.Pass1"),
                                               StringView("unexpected Pass 1 batch count"),
                                               static_cast<uint32_t>(batches.Size())});
        }
        rhi::BindGroupHandle groups[16]{};
        render::BatchBindings2D bindings[16]{};
        for (size_t i = 0; i < batches.Size(); ++i) {
            const render::DrawBatch2D& b = batches[i];
            if (b.kind == render::Draw2DKind::InstancedQuad48B) {
                groups[i] = (b.textureSlots[0] == res->atlasATex) ? res->bgQuadAB : res->bgQuadBB;
            } else {
                groups[i] = (b.textureSlots[0] == res->atlasATex) ? res->bgMeshA : res->bgMeshB;
            }
            bindings[i].groups = Span<const rhi::BindGroupHandle>(&groups[i], 1u);
            bindings[i].textureGroup = 0u;
        }
        render::BatchSubmitConfig cfg{};
        cfg.device = graphDevice;
        cfg.colorTarget = res->sceneRtView;
        cfg.targetExtent = rhi::Extent2D{kWidth, kHeight};
        cfg.instanceGpuBuffer = res->pass1Bufs.instanceBuf;
        cfg.meshVertexGpuBuffer = res->pass1Bufs.meshVertBuf;
        cfg.meshIndex16GpuBuffer = res->pass1Bufs.meshIdx16Buf;
        cfg.meshIndex32GpuBuffer = res->pass1Bufs.meshIdx32Buf;
        cfg.initialColorLoadOp = rhi::LoadOp::Clear;
        cfg.clearColor = rhi::ColorF{18.0f / 255.0f, 26.0f / 255.0f, 44.0f / 255.0f, 1.0f};
        cfg.uploadChunkBytes = 256u * 1024u;
        cfg.allowStallReclaim = false;
        cfg.completeFinalSubmission = false;
        cfg.bindings = Span<const render::BatchBindings2D>(bindings, batches.Size());

        const Result<render::BatchSubmitResult> submitted = batcher->SubmitToDevice(*graphics, cfg);
        if (submitted.IsErr()) {
            return submitted.GetError();
        }
        lastSubmit = submitted.Value();
        return Result<void>::Success();
    }
};

// ============================================================================
// Pass 2: CompositeScissorPass (PassSlot::PostProcess)
// Declares SampledTextureRead(scene_rt) + ColorAttachmentClear(final_rt);
// samples offscreen scene_rt and overlays a hardware-scissored transparent region.
// ============================================================================
class CompositeScissorPass final : public render::IRenderPass {
public:
    SceneResources* res = nullptr;
    GraphEncoderDevice* graphDevice = nullptr;
    render::Graphics2D* graphics = nullptr;
    render::Batcher2D* batcher = nullptr;
    bool enabled = true;
    bool omitSceneRtRead = false;
    bool useUninitSceneRt = false;
    bool loadUninitTargetInsteadOfClear = false;
    bool injectAttachmentFeedback = false;
    uint64_t overrideSceneRtHandle = 0u;
    uint32_t executeCount = 0u;
    render::BatchSubmitResult lastSubmit{};

    [[nodiscard]] StringView Name() const override { return StringView("CompositeScissorPass"); }
    [[nodiscard]] render::PassSlot Slot() const override { return render::PassSlot::PostProcess; }
    [[nodiscard]] bool IsEnabled(const render::RenderContext&) const override { return enabled; }

    [[nodiscard]] Result<void> DescribeUses(const render::RenderContext&,
                                            render::PassUsageList& out) const override {
        Result<void> step = loadUninitTargetInsteadOfClear
                                ? out.Add(render::PassUsage::ColorAttachmentLoad(res->uninitSceneRtTex.value))
                                : out.Add(render::PassUsage::ColorAttachmentClear(res->finalRtTex.value));
        if (step.IsOk() && injectAttachmentFeedback) {
            step = out.Add(render::PassUsage::SampledTextureRead(res->finalRtTex.value));
        }
        if (step.IsOk() && !omitSceneRtRead) {
            const uint64_t sceneHandle = overrideSceneRtHandle != 0u ? overrideSceneRtHandle : res->sceneRtTex.value;
            const uint64_t sampledTex = useUninitSceneRt ? res->uninitSceneRtTex.value : sceneHandle;
            step = out.Add(render::PassUsage::SampledTextureRead(sampledTex));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::SampledTextureRead(res->atlasBTex.value));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass2Bufs.instanceBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass2Bufs.meshVertBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass2Bufs.meshIdx16Buf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexBufferRead));
        }
        return step;
    }

    [[nodiscard]] Result<void> Execute(render::RenderContext&) override {
        ++executeCount;
        const Span<const render::DrawBatch2D> batches = batcher->Batches();
        if (batches.Size() == 0u || batches.Size() > 16u) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03.Pass2"),
                                               StringView("unexpected Pass 2 batch count"),
                                               static_cast<uint32_t>(batches.Size())});
        }
        rhi::BindGroupHandle groups[16]{};
        render::BatchBindings2D bindings[16]{};
        for (size_t i = 0; i < batches.Size(); ++i) {
            const render::DrawBatch2D& b = batches[i];
            if (b.kind == render::Draw2DKind::InstancedQuad48B) {
                groups[i] = res->bgQuadSceneB;
            } else if (b.textureSlots[0] == res->sceneRtTex) {
                groups[i] = res->bgMeshScene;
            } else if (b.textureSlots[0] == res->uninitSceneRtTex) {
                groups[i] = res->bgMeshUninitScene;
            } else {
                groups[i] = res->bgMeshB;
            }
            bindings[i].groups = Span<const rhi::BindGroupHandle>(&groups[i], 1u);
            bindings[i].textureGroup = 0u;
        }
        render::BatchSubmitConfig cfg{};
        cfg.device = graphDevice;
        cfg.colorTarget = res->finalRtView;
        cfg.targetExtent = rhi::Extent2D{kWidth, kHeight};
        cfg.instanceGpuBuffer = res->pass2Bufs.instanceBuf;
        cfg.meshVertexGpuBuffer = res->pass2Bufs.meshVertBuf;
        cfg.meshIndex16GpuBuffer = res->pass2Bufs.meshIdx16Buf;
        cfg.meshIndex32GpuBuffer = res->pass2Bufs.meshIdx32Buf;
        cfg.initialColorLoadOp = rhi::LoadOp::Clear;
        cfg.clearColor = rhi::ColorF{12.0f / 255.0f, 16.0f / 255.0f, 28.0f / 255.0f, 1.0f};
        cfg.uploadChunkBytes = 256u * 1024u;
        cfg.allowStallReclaim = false;
        cfg.completeFinalSubmission = false;
        cfg.bindings = Span<const render::BatchBindings2D>(bindings, batches.Size());

        const Result<render::BatchSubmitResult> submitted = batcher->SubmitToDevice(*graphics, cfg);
        if (submitted.IsErr()) {
            return submitted.GetError();
        }
        lastSubmit = submitted.Value();
        return Result<void>::Success();
    }
};

// ============================================================================
// Pass 3: UiOverlayPass (PassSlot::ScreenCanvasUI)
// Declares ColorAttachmentLoad(final_rt) (read-modify-write) + RmlUi textures;
// composites real Chinese RmlUi 6.1 geometry through Graphics2D + Batcher2D::SubmitToDevice.
// ============================================================================
class UiOverlayPass final : public render::IRenderPass {
public:
    SceneResources* res = nullptr;
    GraphEncoderDevice* graphDevice = nullptr;
    render::Graphics2D* graphics = nullptr;
    render::Batcher2D* batcher = nullptr;
    bool enabled = true;
    bool omitFinalRtRw = false;
    bool omitUiTexRead = false;
    uint32_t executeCount = 0u;
    render::BatchSubmitResult lastSubmit{};

    [[nodiscard]] StringView Name() const override { return StringView("UiOverlayPass"); }
    [[nodiscard]] render::PassSlot Slot() const override { return render::PassSlot::ScreenCanvasUI; }
    [[nodiscard]] bool IsEnabled(const render::RenderContext&) const override { return enabled; }

    [[nodiscard]] Result<void> DescribeUses(const render::RenderContext&,
                                            render::PassUsageList& out) const override {
        Result<void> step = Result<void>::Success();
        if (!omitFinalRtRw) {
            step = out.Add(render::PassUsage::ColorAttachmentLoad(res->finalRtTex.value));
        }
        // Declare every distinct RmlUi texture sampled by Pass 3 batches.
        rhi::TextureHandle seen[16]{};
        uint32_t seenCount = 0u;
        const Span<const render::DrawBatch2D> batches = batcher->Batches();
        for (size_t i = 0; !omitUiTexRead && step.IsOk() && i < batches.Size(); ++i) {
            const rhi::TextureHandle tex = batches[i].textureSlots[0];
            if (!tex.IsValid()) {
                return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("Wire03.Pass3"),
                                                   StringView("Pass 3 UI batch missing valid RHI texture"),
                                                   static_cast<uint32_t>(i)});
            }
            bool dup = false;
            for (uint32_t s = 0; s < seenCount; ++s) {
                if (seen[s] == tex) {
                    dup = true;
                    break;
                }
            }
            if (!dup && seenCount < 16u) {
                seen[seenCount++] = tex;
                step = out.Add(render::PassUsage::SampledTextureRead(tex.value));
            }
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass3Bufs.meshVertBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead));
        }
        if (step.IsOk()) {
            step = out.Add(render::PassUsage::BufferRead(
                res->pass3Bufs.meshIdx16Buf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexBufferRead));
        }
        return step;
    }

    [[nodiscard]] Result<void> Execute(render::RenderContext&) override {
        ++executeCount;
        const Span<const render::DrawBatch2D> batches = batcher->Batches();
        if (batches.Size() == 0u || batches.Size() > 32u) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03.Pass3"),
                                               StringView("unexpected Pass 3 UI batch count"),
                                               static_cast<uint32_t>(batches.Size())});
        }
        rhi::BindGroupHandle groups[32]{};
        render::BatchBindings2D bindings[32]{};
        for (size_t i = 0; i < batches.Size(); ++i) {
            const Result<rhi::BindGroupHandle> bg = res->GetOrCreateUiBindGroup(batches[i].textureSlots[0]);
            if (bg.IsErr()) {
                return bg.GetError();
            }
            groups[i] = bg.Value();
            bindings[i].groups = Span<const rhi::BindGroupHandle>(&groups[i], 1u);
            bindings[i].textureGroup = 0u;
        }
        render::BatchSubmitConfig cfg{};
        cfg.device = graphDevice;
        cfg.colorTarget = res->finalRtView;
        cfg.targetExtent = rhi::Extent2D{kWidth, kHeight};
        cfg.instanceGpuBuffer = res->pass3Bufs.instanceBuf;
        cfg.meshVertexGpuBuffer = res->pass3Bufs.meshVertBuf;
        cfg.meshIndex16GpuBuffer = res->pass3Bufs.meshIdx16Buf;
        cfg.meshIndex32GpuBuffer = res->pass3Bufs.meshIdx32Buf;
        cfg.initialColorLoadOp = rhi::LoadOp::Load;
        cfg.uploadChunkBytes = 256u * 1024u;
        cfg.allowStallReclaim = false;
        cfg.completeFinalSubmission = false;
        cfg.bindings = Span<const render::BatchBindings2D>(bindings, batches.Size());

        const Result<render::BatchSubmitResult> submitted = batcher->SubmitToDevice(*graphics, cfg);
        if (submitted.IsErr()) {
            return submitted.GetError();
        }
        lastSubmit = submitted.Value();
        return Result<void>::Success();
    }
};

inline Result<void> BuildPass1SceneFrame(const SceneResources& res, AllocatorContext alloc,
                                         render::Graphics2D& graphics, render::Batcher2D& batcher) noexcept {
    Result<void> step = graphics.Initialize(alloc, 64u, 256u, 384u);
    if (step.IsOk()) {
        step = batcher.Initialize(alloc, 64u, 256u, 384u);
    }
    if (step.IsErr()) {
        return step;
    }
    graphics.BeginFrame();
    graphics.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
    graphics.SetDefaultPipelines(res.quadAlphaPipeline, res.meshAlphaPipeline);
    graphics.SetDefaultSampler(res.nearestSampler);
    graphics.SetWhiteTexture(res.atlasATex);

    const uint32_t kWhite = render::PackRGBA8(255u, 255u, 255u, 255u);
    render::DrawSubmitOptions spriteOpts{};
    spriteOpts.pipeline = res.quadAlphaPipeline;
    spriteOpts.sampler = res.nearestSampler;
    spriteOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);

    // K=2 instanced sprites: AtlasA Tile 0 + AtlasA Tile 1 + AtlasB transparent emblem overlapping both.
    step = graphics.DrawImage(res.atlasATex, Rect2{Vec2(0.0f, 0.0f), Vec2(0.5f, 0.5f)},
                              Rect2{Vec2(16.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f, kWhite, spriteOpts);
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasATex, Rect2{Vec2(0.5f, 0.0f), Vec2(0.5f, 0.5f)},
                                  Rect2{Vec2(72.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f, kWhite, spriteOpts);
    }
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasBTex, Rect2{Vec2(0.0f, 0.0f), Vec2(0.5f, 1.0f)},
                                  Rect2{Vec2(40.0f, 28.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f, kWhite, spriteOpts);
    }
    // IndexedMesh20B: opaque stripes + semi-transparent coral overlay in upper-right.
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasATex, 136.0f, 16.0f, 48.0f, 48.0f, 0.0f, 0.5f, 0.5f,
                                      1.0f, kWhite);
    }
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasATex, 160.0f, 32.0f, 48.0f, 48.0f, 0.5f, 0.5f, 1.0f,
                                      1.0f, render::PackRGBA8(255u, 255u, 255u, 160u));
    }
    // Bottom-left backdrop in scene_rt (96x96 = exact 2x of 48x48 Tile 1) so Pass 2's scissored overlay blends visibly!
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasATex, 20.0f, 136.0f, 96.0f, 96.0f, 0.5f, 0.0f, 1.0f,
                                      0.5f, kWhite);
    }
    // Upper-right AtlasB "W3" glyph sprite.
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasBTex, Rect2{Vec2(0.5f, 0.0f), Vec2(0.5f, 1.0f)},
                                  Rect2{Vec2(196.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f,
                                  render::PackRGBA8(255u, 232u, 88u, 255u), spriteOpts);
    }
    if (step.IsOk()) {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 2u;
        bcfg.uploadChunkBytes = 256u * 1024u;
        step = batcher.Compile(graphics, bcfg);
    }
    return step;
}

inline Result<void> BuildPass2CompositeFrame(const SceneResources& res, bool useUninitSceneRt, AllocatorContext alloc,
                                             render::Graphics2D& graphics, render::Batcher2D& batcher) noexcept {
    Result<void> step = graphics.Initialize(alloc, 64u, 256u, 384u);
    if (step.IsOk()) {
        step = batcher.Initialize(alloc, 64u, 256u, 384u);
    }
    if (step.IsErr()) {
        return step;
    }
    graphics.BeginFrame();
    graphics.SetActiveCanvas(2u, render::kWorldCanvasDefaultOrder + 10, 0u, 1u);
    graphics.SetDefaultPipelines(res.quadAlphaPipeline, res.meshAlphaPipeline);
    graphics.SetDefaultSampler(res.nearestSampler);
    graphics.SetWhiteTexture(res.sceneRtTex);

    const rhi::TextureHandle srcTex = useUninitSceneRt ? res.uninitSceneRtTex : res.sceneRtTex;
    const uint32_t kWhite = render::PackRGBA8(255u, 255u, 255u, 255u);

    // 1. Sample full offscreen scene_rt onto final_rt (1:1 texel aligned).
    // WebGL2 FBO color targets store ndcY=+1 (top) at GL v=1.0 while uploaded textures use top-row-first v=0.0,
    // so flip V explicitly when sampling the offscreen FBO scene_rt.
    step = EmitTexturedQuadMesh16(graphics, res, srcTex, 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f, 1.0f, 0.0f, kWhite);
    // 2. Picture-in-Picture 1:1 cropped sample of scene_rt [16..112)x[16..112) in bottom-right [152..248) x [144..240).
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, srcTex, 152.0f, 144.0f, 96.0f, 96.0f, 16.0f / 256.0f,
                                      1.0f - (16.0f / 256.0f), 112.0f / 256.0f, 1.0f - (112.0f / 256.0f), kWhite);
    }

    // 3. Hardware Scissor transparent overlay region: [28..108) x [144..224) (80x80).
    if (step.IsOk()) {
        step = graphics.PushClipRect(rhi::Rect2D{28, 144, 80u, 80u});
    }
    // Oversized transparent AtlasB emblem (96x96 = exact 2x of 48x48) extending 8px past all 4 edges of the scissor box.
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasBTex, 20.0f, 136.0f, 96.0f, 96.0f, 0.0f, 0.0f, 0.5f,
                                      1.0f, kWhite);
    }
    // K=2 instanced semi-transparent 1:1 scene_rt echo + cyan AtlasB glyph inside same hardware scissor.
    render::DrawSubmitOptions scOpts{};
    scOpts.pipeline = res.quadAlphaPipeline;
    scOpts.sampler = res.nearestSampler;
    scOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    if (step.IsOk()) {
        step = graphics.DrawImage(
            srcTex, Rect2{Vec2(16.0f / 256.0f, 1.0f - (16.0f / 256.0f)), Vec2(96.0f / 256.0f, -(96.0f / 256.0f))},
            Rect2{Vec2(20.0f, 136.0f), Vec2(96.0f, 96.0f)}, 0.0f, 0.5f,
            render::PackRGBA8(255u, 112u, 224u, 128u), scOpts);
    }
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasBTex, Rect2{Vec2(0.5f, 0.0f), Vec2(0.5f, 1.0f)},
                                  Rect2{Vec2(44.0f, 160.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f,
                                  render::PackRGBA8(96u, 248u, 255u, 220u), scOpts);
    }
    if (step.IsOk()) {
        step = graphics.PopClipRect();
    }

    if (step.IsOk()) {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 2u;
        bcfg.uploadChunkBytes = 256u * 1024u;
        step = batcher.Compile(graphics, bcfg);
    }
    return step;
}

inline Result<void> BuildPass3UiFrame(const SceneResources& res, ui::UiSystem& uiSys, ui::UiContextHandle uiCtx,
                                      AllocatorContext alloc, render::Graphics2D& graphics,
                                      render::Batcher2D& batcher) noexcept {
    Result<void> step = graphics.Initialize(alloc, 128u, 1024u, 2048u);
    if (step.IsOk()) {
        step = batcher.Initialize(alloc, 128u, 1024u, 2048u);
    }
    if (step.IsErr()) {
        return step;
    }
    graphics.BeginFrame();
    graphics.SetActiveCanvas(3u, render::kScreenCanvasDefaultOrder, 0u, 1u);
    graphics.SetDefaultPipelines(res.quadAlphaPipeline, res.meshUiPremulPipeline);
    graphics.SetDefaultSampler(res.nearestSampler);
    graphics.SetWhiteTexture(res.atlasATex);

    uiSys.BeginFrame();
    step = uiSys.UpdateContext(uiCtx, 0.016);
    if (step.IsOk()) {
        step = uiSys.RenderContext(uiCtx, &graphics);
    }
    if (step.IsOk()) {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 1u;
        bcfg.uploadChunkBytes = 256u * 1024u;
        step = batcher.Compile(graphics, bcfg);
    }
    return step;
}

struct GraphRunSummary {
    uint32_t executedPasses = 0u;
    uint32_t totalBarriers = 0u;
    uint32_t imageBarriers = 0u;
    uint32_t bufferBarriers = 0u;
    bool hasSceneRtWriteToSampleEdge = false;
    bool hasFinalRtWriteToLoadEdge = false;
    uint32_t submitCalls = 0u;
    uint32_t gpuCommands = 0u;
    uint32_t renderPasses = 0u;
    uint32_t drawCalls = 0u;
    uint32_t scissorSets = 0u;
};

inline Result<void> ExecuteValidGraphAndSubmit(rhi::IDevice& realDev, SceneResources& res,
                                               render::RenderPipeline& pipeline, SceneOffscreenPass& p1,
                                               CompositeScissorPass& p2, UiOverlayPass& p3, AllocatorContext alloc,
                                               const char* phase, uint32_t frameIndex,
                                               render::RenderClockNowNsFn clockNowNs,
                                               GraphRunSummary& outSummary) noexcept {
    outSummary = GraphRunSummary{};
    realDev.Poll();
    SubmitAuditDevice audit(realDev);
    rhi::CommandEncoder encoder;
    rhi::CommandEncoderDescriptor encDesc{};
    encDesc.label = StringView("Wire03.FrameGraph");
    encDesc.arenaCapacityBytes = 256u * 1024u;
    encDesc.commandLimit = 512u;
    Result<void> step = encoder.Initialize(audit, alloc, encDesc);
    if (step.IsErr()) {
        return step;
    }

    GraphEncoderDevice graphDev(audit, encoder, alloc);
    p1.graphDevice = &graphDev;
    p2.graphDevice = &graphDev;
    p3.graphDevice = &graphDev;

    render::RenderContext rctx{};
    rctx.device = &audit;
    rctx.encoder = &encoder;
    rctx.sceneColorView = res.sceneRtView;
    rctx.swapchainView = res.finalRtView;
    rctx.frameIndex = frameIndex;
    rctx.clockNowNs = clockNowNs;
    rctx.deferStateCommit = true;

    step = pipeline.Render(rctx);
    if (step.IsErr()) {
        graphDev.ClearStagedWrites();
        return step;
    }

    // Graph compiled, validated all resource uses, emitted barriers, and encoded all 3 passes cleanly.
    // Now flush staged buffer writes, seal CommandBuffer, inspect edges/barriers, submit ONCE, and ONLY THEN commit tracker.
    step = graphDev.FlushStagedWrites(audit);
    if (step.IsErr()) {
        pipeline.AbortFrameSubmission();
        encoder.Abort();
        return step;
    }
    rhi::CommandBuffer cmdBuf;
    step = encoder.FinishInto(cmdBuf);
    if (step.IsErr()) {
        pipeline.AbortFrameSubmission();
        return step;
    }

    const Span<const rhi::Barrier> barriers = cmdBuf.Barriers();
    outSummary.executedPasses = pipeline.LastExecutedPassCount();
    outSummary.totalBarriers = static_cast<uint32_t>(barriers.Size());
    for (size_t i = 0; i < barriers.Size(); ++i) {
        const rhi::Barrier& b = barriers[i];
        if (b.kind == rhi::ResourceKind::Texture) {
            outSummary.imageBarriers += 1u;
            if (b.handle == res.sceneRtTex.value && b.oldLayout == rhi::ResourceLayout::ColorAttachment &&
                b.newLayout == rhi::ResourceLayout::ShaderReadOnly) {
                outSummary.hasSceneRtWriteToSampleEdge = true;
                printf("graph_edge phase=%s frame=%u from=SceneOffscreenPass to=CompositeScissorPass resource=scene_rt "
                       "old=%s new=%s\n",
                       phase, frameIndex, LayoutName(b.oldLayout), LayoutName(b.newLayout));
            }
            if (b.handle == res.finalRtTex.value && b.oldLayout == rhi::ResourceLayout::ColorAttachment &&
                b.newLayout == rhi::ResourceLayout::ColorAttachment) {
                outSummary.hasFinalRtWriteToLoadEdge = true;
                printf("graph_edge phase=%s frame=%u from=CompositeScissorPass to=UiOverlayPass resource=final_rt "
                       "old=%s new=%s\n",
                       phase, frameIndex, LayoutName(b.oldLayout), LayoutName(b.newLayout));
            }
        } else if (b.kind == rhi::ResourceKind::Buffer) {
            outSummary.bufferBarriers += 1u;
        }
    }

    const Result<rhi::SubmissionToken> submitted = audit.Submit(cmdBuf);
    if (submitted.IsErr()) {
        pipeline.AbortFrameSubmission();
        return submitted.GetError();
    }
    step = pipeline.CommitFrameSubmission(submitted.Value());
    if (step.IsErr()) {
        return step;
    }
    step = audit.WaitIdle();
    if (step.IsOk()) {
        (void)realDev.GetUploadRing().CollectCompleted(submitted.Value());
    }
    const SubmitAuditStats& st = audit.Stats();
    const render::FramePlanStats& pstats = pipeline.LastPlanStats();
    outSummary.submitCalls = st.submitCalls;
    outSummary.gpuCommands = st.gpuCommands;
    outSummary.renderPasses = st.renderPasses;
    outSummary.drawCalls = st.drawCount + st.drawIndexedCount;
    outSummary.scissorSets = st.setScissorCount;

    const Span<const render::PassSlot> slots = pipeline.LastExecutedSlots();
    const bool slotsOk = slots.Size() == 3u && slots[0] == render::PassSlot::World2DTransparent &&
                         slots[1] == render::PassSlot::PostProcess && slots[2] == render::PassSlot::ScreenCanvasUI;
    printf("wire03_capture phase=%s frame=%u epoch=%u token=%llu executedPasses=%u slotsOk=%u edges=%u "
           "rawBarriers=%u barriers=%u imageBarriers=%u bufferBarriers=%u cacheHit=%u invalidation=%s "
           "compileNs=%llu offscreenPeakBytes=%llu edgeSceneRt=%u edgeFinalRt=%u submits=%u gpuCommands=%u "
           "renderPasses=%u drawCalls=%u scissorSets=%u p1Batches=%u p2Batches=%u p3Batches=%u ringUsed=%llu\n",
           phase, pstats.frameIndex, pstats.deviceEpoch,
           static_cast<unsigned long long>(pstats.lastSubmittedToken.value), outSummary.executedPasses,
           slotsOk ? 1u : 0u, pstats.edgeCount, pstats.rawBarrierCount, outSummary.totalBarriers,
           outSummary.imageBarriers, outSummary.bufferBarriers, pstats.cacheHit ? 1u : 0u,
           render::PrimaryInvalidationReasonName(pstats.invalidationReasons),
           static_cast<unsigned long long>(pstats.compileDurationNs),
           static_cast<unsigned long long>(pstats.offscreenTexturePeakBytes),
           outSummary.hasSceneRtWriteToSampleEdge ? 1u : 0u, outSummary.hasFinalRtWriteToLoadEdge ? 1u : 0u,
           outSummary.submitCalls, outSummary.gpuCommands, outSummary.renderPasses, outSummary.drawCalls,
           outSummary.scissorSets, static_cast<unsigned>(p1.batcher->Batches().Size()),
           static_cast<unsigned>(p2.batcher->Batches().Size()), static_cast<unsigned>(p3.batcher->Batches().Size()),
           static_cast<unsigned long long>(realDev.GetUploadRing().UsedBytes()));

    if (step.IsOk() &&
        (!slotsOk || outSummary.totalBarriers == 0u || !outSummary.hasSceneRtWriteToSampleEdge ||
         !outSummary.hasFinalRtWriteToLoadEdge || outSummary.submitCalls != 1u || outSummary.renderPasses != 3u ||
         pstats.edgeCount < 2u || !pstats.lastSubmittedToken.IsValid())) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03"),
                                           StringView("RenderGraph execution summary invariant failed"),
                                           outSummary.totalBarriers});
    }
    return step;
}

inline bool RunNegativeGraphCheck(const char* name, rhi::IDevice& realDev, SceneResources& res,
                                  render::RenderPipeline& pipeline, SceneOffscreenPass& p1, CompositeScissorPass& p2,
                                  UiOverlayPass& p3, AllocatorContext alloc, const char* expectedFailedPass,
                                  ErrorCode expectedCode, bool expectZeroPass1Execute,
                                  bool expectZeroPass2Execute) noexcept {
    SubmitAuditDevice audit(realDev);
    rhi::CommandEncoder encoder;
    rhi::CommandEncoderDescriptor encDesc{};
    encDesc.label = StringView("Wire03.NegGraph");
    encDesc.arenaCapacityBytes = 256u * 1024u;
    encDesc.commandLimit = 512u;
    if (encoder.Initialize(audit, alloc, encDesc).IsErr()) {
        return false;
    }

    GraphEncoderDevice graphDev(audit, encoder, alloc);
    p1.graphDevice = &graphDev;
    p2.graphDevice = &graphDev;
    p3.graphDevice = &graphDev;
    const uint32_t p1Before = p1.executeCount;
    const uint32_t p2Before = p2.executeCount;
    const uint32_t abortedBefore = pipeline.AbortedCount();
    const uint64_t commitsBefore = pipeline.StateTracker().CommitCount();
    const uint64_t ringBefore = realDev.GetUploadRing().UsedBytes();

    render::RenderContext rctx{};
    rctx.device = &audit;
    rctx.encoder = &encoder;
    rctx.sceneColorView = res.sceneRtView;
    rctx.swapchainView = res.finalRtView;
    rctx.frameIndex = 99u;
    rctx.deferStateCommit = true;

    const Result<void> rendered = pipeline.Render(rctx);
    graphDev.ClearStagedWrites();

    const SubmitAuditStats& st = audit.Stats();
    const StringView failedPass = pipeline.LastFailedPassName();
    const bool rejected = rendered.IsErr() && rendered.Code() == expectedCode;
    const bool passMatched = failedPass == StringView(expectedFailedPass);
    const bool commitsPreserved = (pipeline.StateTracker().CommitCount() == commitsBefore) &&
                                  !pipeline.HasPendingSubmission();
    const bool encoderAborted = (pipeline.AbortedCount() == abortedBefore + 1u) && encoder.CommandCount() == 0u &&
                                encoder.UsageCount() == 0u && encoder.Barriers().IsEmpty() && !encoder.InRenderPass();
    const uint64_t ringAfter = realDev.GetUploadRing().UsedBytes();
    const uint64_t ringDelta = ringAfter >= ringBefore ? (ringAfter - ringBefore) : 0u;
    const bool zeroGpu = st.submitCalls == 0u && st.gpuCommands == 0u && st.writeBufferCalls == 0u &&
                         ringAfter == ringBefore;
    const uint32_t p1ExecDelta = p1.executeCount - p1Before;
    const uint32_t p2ExecDelta = p2.executeCount - p2Before;
    const bool execRuleOk =
        (!expectZeroPass1Execute || p1ExecDelta == 0u) && (!expectZeroPass2Execute || p2ExecDelta == 0u);

    printf("neg_check name=%s rejected=%u code=%u expectedCode=%u failedPass=%.*s expectedPass=%s "
           "commitsPreserved=%u aborted=%u submits=%u gpuCommands=%u writeBuffers=%u p1ExecDelta=%u p2ExecDelta=%u "
           "ringDelta=%llu ringUsed=%llu\n",
           name, rejected ? 1u : 0u, rendered.IsErr() ? static_cast<unsigned>(rendered.Code()) : 0u,
           static_cast<unsigned>(expectedCode), static_cast<int>(failedPass.Size()),
           failedPass.Data() ? failedPass.Data() : "", expectedFailedPass, commitsPreserved ? 1u : 0u,
           encoderAborted ? 1u : 0u, st.submitCalls, st.gpuCommands, st.writeBufferCalls, p1ExecDelta, p2ExecDelta,
           static_cast<unsigned long long>(ringDelta), static_cast<unsigned long long>(ringAfter));
    return rejected && passMatched && commitsPreserved && encoderAborted && zeroGpu && execRuleOk;
}

inline bool RunSegmentedSecondSubmitFailureCheck(rhi::IDevice& realDev, SceneResources& res,
                                                 render::RenderPipeline& pipeline, SceneOffscreenPass& p1,
                                                 CompositeScissorPass& p2, UiOverlayPass& p3, AllocatorContext alloc,
                                                 render::RenderClockNowNsFn clockNowNs) noexcept {
    SubmitAuditDevice audit(realDev);
    audit.SetFailOnSubmitAttempt(2u, ErrorCode::InternalError);

    rhi::CommandEncoder enc0;
    rhi::CommandEncoder enc1;
    rhi::CommandEncoderDescriptor encDesc{};
    encDesc.label = StringView("Wire03.Segmented");
    encDesc.arenaCapacityBytes = 256u * 1024u;
    encDesc.commandLimit = 512u;
    if (enc0.Initialize(audit, alloc, encDesc).IsErr() || enc1.Initialize(audit, alloc, encDesc).IsErr()) {
        return false;
    }

    GraphEncoderDevice graphDev0(audit, enc0, alloc);
    GraphEncoderDevice graphDev1(audit, enc1, alloc);
    p1.graphDevice = &graphDev0;
    p2.graphDevice = &graphDev1;
    p3.graphDevice = &graphDev1;

    struct SegFlushState {
        SubmitAuditDevice* auditDev;
        GraphEncoderDevice* g0;
        GraphEncoderDevice* g1;
    };
    SegFlushState flushState{&audit, &graphDev0, &graphDev1};
    auto preSubmit = [](uint32_t segIndex, void* ud) noexcept -> Result<void> {
        SegFlushState* st = static_cast<SegFlushState*>(ud);
        if (segIndex == 0u) {
            return st->g0->FlushStagedWrites(*st->auditDev);
        }
        if (segIndex == 1u) {
            return st->g1->FlushStagedWrites(*st->auditDev);
        }
        return Result<void>::Success();
    };

    rhi::CommandBuffer cmd0;
    rhi::CommandBuffer cmd1;
    render::FrameSegmentSpec segments[2]{};
    segments[0] = render::FrameSegmentSpec{0u, 1u, &enc0, &cmd0};
    segments[1] = render::FrameSegmentSpec{1u, 2u, &enc1, &cmd1};

    render::RenderContext rctx{};
    rctx.device = &audit;
    rctx.sceneColorView = res.sceneRtView;
    rctx.swapchainView = res.finalRtView;
    rctx.frameIndex = 50u;
    rctx.clockNowNs = clockNowNs;

    render::SegmentedSubmitResult segRes{};
    const Result<void> failed = pipeline.ExecuteSegmentedFrame(
        rctx, Span<const render::FrameSegmentSpec>(segments, 2u), preSubmit, &flushState, segRes);
    graphDev0.ClearStagedWrites();
    graphDev1.ClearStagedWrites();
    audit.ClearSubmitFailureInjection();

    // Drain Segment 0's real WebGL2 submission cleanly before checking state.
    const Result<void> waited = realDev.WaitIdle();
    if (segRes.lastValidPrefixToken.IsValid()) {
        (void)realDev.GetUploadRing().CollectCompleted(segRes.lastValidPrefixToken);
    }

    const Result<rhi::ResourceSnapshot> sceneSnap =
        pipeline.StateTracker().Query(rhi::ResourceKind::Texture, res.sceneRtTex.value);
    const Result<rhi::ResourceSnapshot> finalSnap =
        pipeline.StateTracker().Query(rhi::ResourceKind::Texture, res.finalRtTex.value);
    const bool sceneValid = sceneSnap.IsOk() && sceneSnap.Value().contentsValid;
    const bool finalInvalidated = finalSnap.IsOk() && !finalSnap.Value().contentsValid;

    // Verify Load on invalidated final_rt is rejected until freshly cleared!
    p1.enabled = false;
    p2.enabled = false;
    const bool loadAfterInvalidRejected =
        RunNegativeGraphCheck("neg_load_after_seg2_partial_fail", realDev, res, pipeline, p1, p2, p3, alloc,
                              "UiOverlayPass", ErrorCode::InvalidState, true, true);
    p1.enabled = true;
    p2.enabled = true;

    const bool segOk = failed.IsErr() && failed.Code() == ErrorCode::InternalError && waited.IsOk() &&
                       segRes.totalSegments == 2u && segRes.succeededSegments == 1u &&
                       segRes.failedSegmentIndex == 1u && segRes.lastValidPrefixToken.IsValid() &&
                       !segRes.allSucceeded && !segRes.presented && segRes.partialExecutionSuspected &&
                       audit.Stats().submitCalls == 1u && sceneValid && finalInvalidated && loadAfterInvalidRejected;

    printf("wire03_segmented_fail ok=%u succeededSegments=%u failedSegment=%u prefixToken=%llu "
           "prefixTokenValid=%u presented=%u auditSubmits=%u sceneValid=%u finalInvalidated=%u "
           "loadAfterInvalidRejected=%u ringPendingSeg1=%llu\n",
           segOk ? 1u : 0u, segRes.succeededSegments, segRes.failedSegmentIndex,
           static_cast<unsigned long long>(segRes.lastValidPrefixToken.value),
           segRes.lastValidPrefixToken.IsValid() ? 1u : 0u, segRes.presented ? 1u : 0u, audit.Stats().submitCalls,
           sceneValid ? 1u : 0u, finalInvalidated ? 1u : 0u, loadAfterInvalidRejected ? 1u : 0u,
           static_cast<unsigned long long>(realDev.GetUploadRing().UsedBytes()));
    return segOk;
}

template <class Device>
inline bool RunG08HardwareChecks(Device& realDev, const SceneResources& res, AllocatorContext alloc,
                                 Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>)) noexcept {
    constexpr uint32_t kG08Size = 32u;
    constexpr uint32_t kG08Bytes = kG08Size * kG08Size * 4u;

    rhi::TextureHandle g08Rt{};
    rhi::TextureViewHandle g08RtView{};
    rhi::TextureHandle g08Transient{};
    rhi::TextureViewHandle g08TransientView{};
    rhi::BufferHandle g08Buf4k{};

    rhi::TextureDesc td{};
    td.label = StringView("Wire03.G08.RT");
    td.dimension = rhi::TextureDimension::Dim2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = rhi::Extent3D{kG08Size, kG08Size, 1u};
    td.mipLevels = 1u;
    td.arrayLayers = 1u;
    td.sampleCount = 1u;
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;

    rhi::BufferDesc bd{};
    bd.label = StringView("Wire03.G08.Buf4K");
    bd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::CPUToGPU;
    bd.size = 4096u;

    Result<void> setup = TakeHandle(realDev.CreateTexture(td), g08Rt);
    if (setup.IsOk()) {
        setup = TakeHandle(realDev.CreateTextureView(g08Rt, rhi::TextureViewDesc{}), g08RtView);
    }
    if (setup.IsOk()) {
        td.label = StringView("Wire03.G08.Transient");
        setup = TakeHandle(realDev.CreateTexture(td), g08Transient);
    }
    if (setup.IsOk()) {
        setup = TakeHandle(realDev.CreateTextureView(g08Transient, rhi::TextureViewDesc{}), g08TransientView);
    }
    if (setup.IsOk()) {
        setup = TakeHandle(realDev.CreateBuffer(bd), g08Buf4k);
    }

    auto cleanup = [&]() noexcept {
        (void)realDev.WaitIdle();
        const rhi::SubmissionToken tok = realDev.LastSubmittedToken();
        if (tok.IsValid()) {
            (void)realDev.GetUploadRing().CollectCompleted(tok);
        }
        if (g08RtView.IsValid()) (void)realDev.DestroyTextureView(g08RtView);
        if (g08Rt.IsValid()) (void)realDev.DestroyTexture(g08Rt);
        if (g08TransientView.IsValid()) (void)realDev.DestroyTextureView(g08TransientView);
        if (g08Transient.IsValid()) (void)realDev.DestroyTexture(g08Transient);
        if (g08Buf4k.IsValid()) (void)realDev.DestroyBuffer(g08Buf4k);
        realDev.CollectGarbage();
    };

    if (setup.IsErr()) {
        cleanup();
        return false;
    }

    struct G08FlexPass final : render::IRenderPass {
        const char* name = "G08Pass";
        render::PassSlot slot = render::PassSlot::PreWorld2D;
        bool enabled = true;
        render::PassFlags flags = render::PassFlags::None;
        bool hasRpDesc = false;
        render::RenderPassAttachmentDesc rpDesc{};
        render::PassUsage uses[6]{};
        uint32_t useCount = 0u;
        Result<void> (*execFn)(render::RenderContext&, void*) noexcept = nullptr;
        void* ud = nullptr;
        mutable uint32_t execCount = 0u;

        void ClearUses() noexcept { useCount = 0u; }
        void AddUse(const render::PassUsage& u) noexcept {
            if (useCount < 6u) uses[useCount++] = u;
        }
        [[nodiscard]] StringView Name() const override { return StringView(name); }
        [[nodiscard]] render::PassSlot Slot() const override { return slot; }
        [[nodiscard]] bool IsEnabled(const render::RenderContext&) const override { return enabled; }
        [[nodiscard]] render::PassFlags Flags(const render::RenderContext&) const override { return flags; }
        [[nodiscard]] bool DescribeRenderPass(const render::RenderContext&,
                                              render::RenderPassAttachmentDesc& out) const override {
            if (!hasRpDesc) return false;
            out = rpDesc;
            return true;
        }
        [[nodiscard]] Result<void> DescribeUses(const render::RenderContext&,
                                                render::PassUsageList& out) const override {
            for (uint32_t i = 0; i < useCount; ++i) {
                const Result<void> s = out.Add(uses[i]);
                if (s.IsErr()) return s;
            }
            return Result<void>::Success();
        }
        [[nodiscard]] Result<void> Execute(render::RenderContext& ctx) override {
            ++execCount;
            return execFn != nullptr ? execFn(ctx, ud) : Result<void>::Success();
        }
    };

    uint32_t mergePhysical = 0u;
    uint32_t unmergePhysical = 0u;
    uint32_t mergeDiffBytes = kG08Bytes;
    bool emptyClearOk = false;
    bool deadCulledOk = false;
    bool planned96Rejected = false;
    uint32_t planned96Writes = 999u;
    uint32_t planned96Submits = 999u;
    bool planned48Ok = false;
    uint32_t diagOffEdges = 999u;
    uint32_t diagOnDemandEdges = 0u;
    bool diagParityOk = false;
    bool cacheHitRecheckOk = false;

    // 1. Physical pass merging (ClearTargetPass + Batch2DPass) vs merge-disabled control (0-byte GPU readback diff)
    //    + empty clear-only frame on real WebGL2 hardware.
    {
        Array<uint8_t> mergedPx(alloc);
        Array<uint8_t> unmergedPx(alloc);
        Array<uint8_t> emptyPx(alloc);
        auto initBuf = [&](Array<uint8_t>& buf) noexcept -> bool {
            if (!buf.Reserve(kG08Bytes)) return false;
            for (uint32_t i = 0; i < kG08Bytes; ++i) {
                if (!buf.TryPushBack(0u)) return false;
            }
            return true;
        };
        if (!initBuf(mergedPx) || !initBuf(unmergedPx) || !initBuf(emptyPx)) {
            cleanup();
            return false;
        }

        G08FlexPass clearPass;
        clearPass.name = "G08ClearTarget";
        clearPass.slot = render::PassSlot::PreWorld2D;
        clearPass.flags = render::PassFlags::AllowPassMerge;
        clearPass.hasRpDesc = true;
        clearPass.rpDesc.colorAttachmentCount = 1u;
        clearPass.rpDesc.colorAttachments[0].view = g08RtView;
        clearPass.rpDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
        clearPass.rpDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
        clearPass.rpDesc.colorAttachments[0].clearValue = rhi::ColorF{0.1f, 0.2f, 0.3f, 1.0f};
        clearPass.rpDesc.surfaceExtent = rhi::Extent2D{kG08Size, kG08Size};
        clearPass.rpDesc.renderArea = rhi::Rect2D{0, 0, kG08Size, kG08Size};
        clearPass.rpDesc.isEmptyClearOnly = true;
        clearPass.AddUse(render::PassUsage::ColorAttachmentClear(g08Rt.value));

        struct DrawOnlyCtx {
            const SceneResources* res;
        };
        DrawOnlyCtx drawCtx{&res};
        G08FlexPass batchPass;
        batchPass.name = "G08Batch2D";
        batchPass.slot = render::PassSlot::World2DTransparent;
        batchPass.flags = render::PassFlags::AllowPassMerge;
        batchPass.hasRpDesc = true;
        batchPass.rpDesc = clearPass.rpDesc;
        batchPass.rpDesc.colorAttachments[0].loadOp = rhi::LoadOp::Load;
        batchPass.rpDesc.isEmptyClearOnly = false;
        batchPass.AddUse(render::PassUsage::ColorAttachmentLoad(g08Rt.value));
        batchPass.AddUse(render::PassUsage::SampledTextureRead(res.atlasATex.value));
        batchPass.AddUse(render::PassUsage::BufferRead(res.pass1Bufs.meshVertBuf.value,
                                                       rhi::PipelineStage::VertexInput,
                                                       rhi::AccessFlags::VertexBufferRead));
        batchPass.AddUse(render::PassUsage::BufferRead(res.pass1Bufs.meshIdx16Buf.value,
                                                       rhi::PipelineStage::VertexInput,
                                                       rhi::AccessFlags::IndexBufferRead));
        batchPass.ud = &drawCtx;
        batchPass.execFn = [](render::RenderContext& c, void* ud) noexcept -> Result<void> {
            const DrawOnlyCtx* d = static_cast<const DrawOnlyCtx*>(ud);
            rhi::ViewportRect vp{};
            vp.x = 0.0f;
            vp.y = 0.0f;
            vp.width = static_cast<float>(kG08Size);
            vp.height = static_cast<float>(kG08Size);
            vp.minDepth = 0.0f;
            vp.maxDepth = 1.0f;
            Result<void> s = c.encoder->SetViewport(vp);
            if (s.IsOk()) s = c.encoder->SetScissor(rhi::Rect2D{0, 0, kG08Size, kG08Size});
            if (s.IsOk()) s = c.encoder->SetPipeline(d->res->meshAlphaPipeline);
            if (s.IsOk()) s = c.encoder->SetBindGroup(0u, d->res->bgMeshA, {});
            if (s.IsOk()) s = c.encoder->SetVertexBuffer(0u, d->res->pass1Bufs.meshVertBuf, 0u);
            if (s.IsOk()) s = c.encoder->SetIndexBuffer(d->res->pass1Bufs.meshIdx16Buf, rhi::IndexFormat::Uint16, 0u);
            if (s.IsOk()) s = c.encoder->DrawIndexed(6u, 1u, 0u, 0, 0u);
            return s;
        };

        render::RenderPipeline pipe;
        uint64_t g08Scope = 80000u;
        bool initOk = pipe.Initialize(alloc, 8u, 64u).IsOk() && pipe.RegisterPass(&clearPass).IsOk() &&
                      pipe.RegisterPass(&batchPass).IsOk() &&
                      MarkTextureCopyDstInTracker(realDev, pipe.StateTracker(), res.atlasATex, g08Scope).IsOk() &&
                      MarkBufferValidInTracker(realDev, pipe.StateTracker(), res.pass1Bufs.meshVertBuf, g08Scope).IsOk() &&
                      MarkBufferValidInTracker(realDev, pipe.StateTracker(), res.pass1Bufs.meshIdx16Buf, g08Scope).IsOk();

        auto runMergeFrame = [&](bool enableMerge, bool enableBatch, uint32_t frameIdx,
                                 Span<uint8_t> outPixels, uint32_t& outPhys, uint32_t& outBeginRp) noexcept -> bool {
            batchPass.enabled = enableBatch;
            SubmitAuditDevice audit(realDev);
            rhi::CommandEncoder enc;
            rhi::CommandEncoderDescriptor ed{};
            ed.arenaCapacityBytes = 64u * 1024u;
            ed.commandLimit = 128u;
            if (enc.Initialize(audit, alloc, ed).IsErr()) return false;
            render::RenderContext ctx{};
            ctx.device = &audit;
            ctx.encoder = &enc;
            ctx.frameIndex = frameIdx;
            ctx.enablePassMerging = enableMerge;
            ctx.deferStateCommit = true;
            if (pipe.Render(ctx).IsErr()) return false;
            rhi::CommandBuffer cb;
            if (enc.FinishInto(cb).IsErr()) {
                pipe.AbortFrameSubmission();
                return false;
            }
            const Result<rhi::SubmissionToken> tok = audit.Submit(cb);
            if (tok.IsErr()) {
                pipe.AbortFrameSubmission();
                return false;
            }
            if (pipe.CommitFrameSubmission(tok.Value()).IsErr()) return false;
            if (audit.WaitIdle().IsErr()) return false;
            (void)realDev.GetUploadRing().CollectCompleted(tok.Value());
            outPhys = pipe.LastPlanStats().physicalPassCount;
            outBeginRp = audit.Stats().renderPasses;
            if (readback(realDev, g08Rt, outPixels).IsErr()) return false;
            return MarkTextureCopySrcInTracker(pipe.StateTracker(), g08Rt, g08Scope).IsOk();
        };

        uint32_t mergedBeginRp = 0u;
        uint32_t unmergedBeginRp = 0u;
        uint32_t emptyPhys = 0u;
        uint32_t emptyBeginRp = 0u;
        if (initOk && runMergeFrame(true, true, 1u, mergedPx.AsSpan(), mergePhysical, mergedBeginRp) &&
            runMergeFrame(false, true, 2u, unmergedPx.AsSpan(), unmergePhysical, unmergedBeginRp) &&
            runMergeFrame(true, false, 3u, emptyPx.AsSpan(), emptyPhys, emptyBeginRp)) {
            uint32_t diffs = 0u;
            for (size_t i = 0; i < kG08Bytes; ++i) {
                if (mergedPx[i] != unmergedPx[i]) ++diffs;
            }
            mergeDiffBytes = diffs;
            // Clear color {0.1, 0.2, 0.3, 1.0} -> approx (26, 51, 77, 255).
            const uint8_t r0 = emptyPx[0];
            const uint8_t g0 = emptyPx[1];
            const uint8_t b0 = emptyPx[2];
            const uint8_t a0 = emptyPx[3];
            emptyClearOk = (emptyPhys == 1u && emptyBeginRp == 1u && mergedBeginRp == 1u && unmergedBeginRp == 2u &&
                            r0 >= 24u && r0 <= 27u && g0 >= 50u && g0 <= 52u && b0 >= 75u && b0 <= 78u && a0 == 255u);
        }
    }

    // 2. Dead-pass culling + side-effect root preservation.
    {
        G08FlexPass deadPass;
        deadPass.name = "G08DeadTransient";
        deadPass.slot = render::PassSlot::PreWorld2D;
        deadPass.flags = render::PassFlags::AllowCulling;
        deadPass.AddUse(render::PassUsage::TransientColorAttachmentClear(g08Transient.value));

        G08FlexPass rootPass;
        rootPass.name = "G08RootSideEffect";
        rootPass.slot = render::PassSlot::PresentBlit;
        rootPass.flags = render::PassFlags::HasSideEffect;
        rootPass.AddUse(render::PassUsage::ColorAttachmentClear(g08Rt.value));

        render::RenderPipeline pipe;
        rhi::CommandEncoder enc;
        rhi::CommandEncoderDescriptor ed{};
        ed.arenaCapacityBytes = 32u * 1024u;
        if (pipe.Initialize(alloc, 8u, 32u).IsOk() && pipe.RegisterPass(&deadPass).IsOk() &&
            pipe.RegisterPass(&rootPass).IsOk() && enc.Initialize(realDev, alloc, ed).IsOk()) {
            render::RenderContext ctx{};
            ctx.device = &realDev;
            ctx.encoder = &enc;
            ctx.enableDeadPassCulling = true;
            if (pipe.Render(ctx).IsOk()) {
                deadCulledOk = (deadPass.execCount == 0u && rootPass.execCount == 1u &&
                                pipe.LastPlanStats().culledPassCount == 1u &&
                                pipe.LastPlanStats().livePassCount == 1u);
            }
        }
    }

    // 3. Planned buffer upload byte-range preflight (4 KiB buffer, [0, 48) write -> [0, 96) read rejected with 0 writes/submits;
    //    [0, 48) read succeeds and advances ContentVersion).
    {
        uint8_t bytes48[48]{};
        for (size_t i = 0; i < 48u; ++i) bytes48[i] = static_cast<uint8_t>(i + 7u);
        render::PlannedBufferUpload up48{};
        up48.buffer = g08Buf4k;
        up48.offset = 0u;
        up48.bytes = Span<const rhi::u8>(bytes48, 48u);

        G08FlexPass readPass;
        readPass.name = "G08Buf4kReader";
        readPass.slot = render::PassSlot::World2DOpaque;
        readPass.AddUse(render::PassUsage::BufferRead(g08Buf4k.value, rhi::PipelineStage::VertexShader,
                                                      rhi::AccessFlags::UniformRead, 0u, 96u));
        readPass.AddUse(render::PassUsage::ColorAttachmentClear(g08Rt.value));

        render::RenderPipeline pipe;
        if (pipe.Initialize(alloc, 8u, 32u).IsOk() && pipe.RegisterPass(&readPass).IsOk()) {
            SubmitAuditDevice audit(realDev);
            rhi::CommandEncoder enc;
            rhi::CommandEncoderDescriptor ed{};
            ed.arenaCapacityBytes = 32u * 1024u;
            rhi::CommandBuffer cb;
            render::FrameSegmentSpec seg{0u, 1u, &enc, &cb};
            render::RenderContext ctx{};
            ctx.device = &audit;
            ctx.plannedUploads = Span<const render::PlannedBufferUpload>(&up48, 1u);
            if (enc.Initialize(audit, alloc, ed).IsOk()) {
                render::SegmentedSubmitResult segRes{};
                const Result<void> bad96 = pipe.ExecuteSegmentedFrame(
                    ctx, Span<const render::FrameSegmentSpec>(&seg, 1u), nullptr, nullptr, segRes);
                planned96Writes = audit.Stats().writeBufferCalls;
                planned96Submits = audit.Stats().submitCalls;
                planned96Rejected = (bad96.Code() == ErrorCode::InvalidState && planned96Writes == 0u &&
                                     planned96Submits == 0u && readPass.execCount == 0u &&
                                     pipe.ContentVersion(rhi::ResourceKind::Buffer, g08Buf4k.value) == 0u);
            }
            // Fix read range to [0, 48) -> succeeds and updates ContentVersion to 1!
            readPass.ClearUses();
            readPass.AddUse(render::PassUsage::BufferRead(g08Buf4k.value, rhi::PipelineStage::VertexShader,
                                                          rhi::AccessFlags::UniformRead, 0u, 48u));
            readPass.AddUse(render::PassUsage::ColorAttachmentClear(g08Rt.value));
            audit.ResetStats();
            if (enc.Initialize(audit, alloc, ed).IsOk()) {
                render::SegmentedSubmitResult goodRes{};
                const Result<void> ok48 = pipe.ExecuteSegmentedFrame(
                    ctx, Span<const render::FrameSegmentSpec>(&seg, 1u), nullptr, nullptr, goodRes);
                (void)realDev.WaitIdle();
                if (goodRes.lastValidPrefixToken.IsValid()) {
                    (void)realDev.GetUploadRing().CollectCompleted(goodRes.lastValidPrefixToken);
                }
                planned48Ok = (ok48.IsOk() && goodRes.allSucceeded && audit.Stats().writeBufferCalls == 1u &&
                               audit.Stats().submitCalls == 1u &&
                               pipe.ContentVersion(rhi::ResourceKind::Buffer, g08Buf4k.value) == 1u);
            }
        }
    }

    // 4. On-demand diagnostic edges parity + cache-hit re-verification of actual bindings.
    {
        struct SwapData {
            rhi::TextureViewHandle expectedView;
            rhi::TextureViewHandle swappedView;
            bool swapNow;
        };
        SwapData sw{g08RtView, g08TransientView, false};

        G08FlexPass p0;
        p0.name = "G08DiagP0";
        p0.slot = render::PassSlot::PreWorld2D;
        p0.AddUse(render::PassUsage::ColorAttachmentClear(g08Rt.value));
        p0.ud = &sw;
        p0.execFn = [](render::RenderContext& c, void* ud) noexcept -> Result<void> {
            const SwapData* d = static_cast<const SwapData*>(ud);
            rhi::RenderPassColorAttachment att{};
            att.view = d->swapNow ? d->swappedView : d->expectedView;
            att.loadOp = rhi::LoadOp::Clear;
            att.storeOp = rhi::StoreOp::Store;
            rhi::RenderPassDesc rpd{};
            rpd.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&att, 1u);
            const Result<void> b = c.encoder->BeginRenderPass(rpd);
            return b.IsErr() ? b : c.encoder->EndRenderPass();
        };

        G08FlexPass p1;
        p1.name = "G08DiagP1";
        p1.slot = render::PassSlot::World2DOpaque;
        p1.AddUse(render::PassUsage::ColorAttachmentLoad(g08Rt.value));

        render::RenderPipeline pipe;
        rhi::CommandEncoder enc;
        rhi::CommandEncoderDescriptor ed{};
        ed.arenaCapacityBytes = 32u * 1024u;
        if (pipe.Initialize(alloc, 8u, 32u).IsOk() && pipe.RegisterPass(&p0).IsOk() && pipe.RegisterPass(&p1).IsOk() &&
            enc.Initialize(realDev, alloc, ed).IsOk()) {
            render::RenderContext ctx{};
            ctx.device = &realDev;
            ctx.encoder = &enc;
            ctx.generateDiagnosticEdges = false;
            if (pipe.Render(ctx).IsOk()) {
                diagOffEdges = pipe.LastPlanStats().edgeCount;
                if (pipe.BuildDiagnosticEdges().IsOk()) {
                    diagOnDemandEdges = pipe.LastPlanStats().edgeCount;
                }
            }
            // Warm cache hit succeeds, then swapping actual binding inside Execute MUST be caught on cache hit!
            if (enc.Initialize(realDev, alloc, ed).IsOk()) {
                ctx.frameIndex = 1u;
                const bool warmHit = pipe.Render(ctx).IsOk() && pipe.LastPlanStats().cacheHit;
                sw.swapNow = true;
                bool caughtSwap = false;
                if (enc.Initialize(realDev, alloc, ed).IsOk()) {
                    ctx.frameIndex = 2u;
                    caughtSwap = (pipe.Render(ctx).Code() == ErrorCode::InvalidState &&
                                  pipe.LastFailedPassName() == StringView("G08DiagP0"));
                }
                cacheHitRecheckOk = warmHit && caughtSwap;
            }
            // Diagnostic-edge toggle parity on intra-pass feedback loop!
            sw.swapNow = false;
            p1.AddUse(render::PassUsage::SampledTextureRead(g08Rt.value));
            Result<void> rOff = Result<void>::Success();
            Result<void> rOn = Result<void>::Success();
            StringView pOff{};
            StringView pOn{};
            if (enc.Initialize(realDev, alloc, ed).IsOk()) {
                ctx.generateDiagnosticEdges = false;
                rOff = pipe.Render(ctx);
                pOff = pipe.LastFailedPassName();
            }
            if (enc.Initialize(realDev, alloc, ed).IsOk()) {
                ctx.generateDiagnosticEdges = true;
                rOn = pipe.Render(ctx);
                pOn = pipe.LastFailedPassName();
            }
            diagParityOk = (rOff.IsErr() && rOn.IsErr() && rOff.Code() == rOn.Code() && pOff == pOn &&
                            pOff == StringView("G08DiagP1"));
        }
    }

    cleanup();
    const bool allOk = (mergePhysical == 1u && unmergePhysical == 2u && mergeDiffBytes == 0u && emptyClearOk &&
                        deadCulledOk && planned96Rejected && planned96Writes == 0u && planned96Submits == 0u &&
                        planned48Ok && diagOffEdges == 0u && diagOnDemandEdges >= 1u && diagParityOk &&
                        cacheHitRecheckOk);
    printf("wire03_g08 ok=%u mergePhysical=%u unmergePhysical=%u mergeDiffBytes=%u emptyClearOk=%u "
           "deadCulled=%u planned96Rejected=%u planned96Writes=%u planned96Submits=%u planned48Ok=%u "
           "diagOffEdges=%u diagOnDemandEdges=%u diagParityOk=%u cacheHitRecheckOk=%u\n",
           allOk ? 1u : 0u, mergePhysical, unmergePhysical, mergeDiffBytes, emptyClearOk ? 1u : 0u,
           deadCulledOk ? 1u : 0u, planned96Rejected ? 1u : 0u, planned96Writes, planned96Submits,
           planned48Ok ? 1u : 0u, diagOffEdges, diagOnDemandEdges, diagParityOk ? 1u : 0u,
           cacheHitRecheckOk ? 1u : 0u);
    return allOk;
}

template <class Device>
inline Result<void> RenderWire03Session(Device& device, AllocatorContext alloc,
                                        Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>),
                                        render::RenderClockNowNsFn clockNowNs = nullptr) noexcept {
    SceneResources res;
    Result<void> step = res.Create(device, alloc);

    // Real RmlUi 6.1 Chinese HUD system (rasterizer=nullptr -> deterministic glyph rasterizer
    // for exact 0-pixel-diff verification on Chrome 158 WebGL2).
    ui::UiSystem uiSys;
    ui::UiContextHandle uiCtx{};
    render::Graphics2D pass3Graphics;
    render::Batcher2D pass3Batcher;

    if (step.IsOk()) {
        ui::UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = &device;
        uiCfg.graphics2D = &pass3Graphics;
        uiCfg.rasterizer = nullptr;
        uiCfg.atlasConfig.pageWidth = 256u;
        uiCfg.atlasConfig.pageHeight = 256u;
        uiCfg.atlasConfig.maxPages = 2u;
        uiCfg.meshSubmitMode = ui::UiMeshSubmitMode::CpuTransformed;
        step = uiSys.Initialize(uiCfg);
    }
    if (step.IsOk()) {
        // 4x4 uniform premultiplied dark navy HUD backdrop texture (alpha=210 -> RGB premultiplied).
        uint8_t hudPanel[4u * 4u * 4u];
        for (size_t i = 0; i < 16u; ++i) {
            hudPanel[i * 4u + 0u] = 14u;
            hudPanel[i * 4u + 1u] = 22u;
            hudPanel[i * 4u + 2u] = 44u;
            hudPanel[i * 4u + 3u] = 216u;
        }
        step = uiSys.RegisterTextureAsset(StringView("hud_panel.rgba"), 4u, 4u,
                                          Span<const uint8_t>(hudPanel, sizeof(hudPanel)));
    }
    if (step.IsOk()) {
        step = TakeHandle(uiSys.CreateContext(StringView("wire03_hud"), static_cast<int32_t>(kWidth),
                                              static_cast<int32_t>(kHeight), 1.0f),
                          uiCtx);
    }
    if (step.IsOk()) {
        // Real UTF-8 Chinese HUD text rendered via RmlUi 6.1 -> DynamicGlyphAtlas -> Graphics2D.
        static const char kHudRml[] =
            "<rml><head><style>"
            "body { font-family: NovaCJK; font-size: 16px; width: 256px; height: 256px; margin: 0; padding: 0; }"
            "#hud_bar { position: absolute; left: 12px; top: 88px; width: 232px; height: 40px; "
            "padding-left: 10px; padding-top: 10px; decorator: image(hud_panel.rgba); color: #ffea60; }"
            "</style></head>"
            "<body><div id=\"hud_bar\">\xE4\xB8\xAD\xE6\x96\x87\xE5\xB8\xA7\xE5\x9B\xBE \xC2\xB7 "
            "\xE5\xBE\x97\xE5\x88\x86 128</div></body></rml>";
        ui::UiDocumentHandle doc{};
        step = TakeHandle(uiSys.LoadDocumentFromMemory(uiCtx, StringView(kHudRml), StringView("wire03_hud.rml")), doc);
    }

    render::Graphics2D pass1Graphics;
    render::Batcher2D pass1Batcher;
    render::Graphics2D pass2Graphics;
    render::Batcher2D pass2Batcher;
    render::Graphics2D pass2UninitGraphics;
    render::Batcher2D pass2UninitBatcher;

    if (step.IsOk()) {
        step = BuildPass1SceneFrame(res, alloc, pass1Graphics, pass1Batcher);
    }
    if (step.IsOk()) {
        step = BuildPass2CompositeFrame(res, false, alloc, pass2Graphics, pass2Batcher);
    }
    if (step.IsOk()) {
        step = BuildPass2CompositeFrame(res, true, alloc, pass2UninitGraphics, pass2UninitBatcher);
    }
    if (step.IsOk()) {
        step = BuildPass3UiFrame(res, uiSys, uiCtx, alloc, pass3Graphics, pass3Batcher);
    }
    if (step.IsOk()) {
        step = device.WaitIdle();
        if (step.IsOk()) {
            const rhi::SubmissionToken lastTok = device.LastSubmittedToken();
            if (lastTok.IsValid()) {
                (void)device.GetUploadRing().CollectCompleted(lastTok);
            }
            device.CollectGarbage();
        }
    }

    if (step.IsOk()) {
        const ui::UiRenderStats uiStats = uiSys.GetRenderStats();
        const ui::GlyphAtlasStats atlasStats = uiSys.GetAtlas()->Stats();
        printf("wire03_ui draws=%u g2dSubmissions=%u verts=%u indices=%u glyphsRasterized=%llu uiBatches=%u\n",
               uiStats.drawCommandsLastFrame, static_cast<unsigned>(uiStats.graphics2DSubmissions),
               uiStats.verticesLastFrame, uiStats.indicesLastFrame,
               static_cast<unsigned long long>(atlasStats.glyphsRasterized),
               static_cast<unsigned>(pass3Batcher.Batches().Size()));
        if (uiStats.drawCommandsLastFrame < 2u || uiStats.graphics2DSubmissions < 2u ||
            atlasStats.glyphsRasterized < 4u || pass3Batcher.Batches().Size() < 2u) {
            step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03.UI"),
                                               StringView("RmlUi Chinese HUD did not emit expected geometry/glyphs"),
                                               uiStats.drawCommandsLastFrame});
        }
    }

    // Initialize formal RenderPipeline (RenderGraph scheduler + 3-axis ResourceStateTracker + Plan Cache).
    render::RenderPipeline pipeline;
    SceneOffscreenPass pass1;
    CompositeScissorPass pass2;
    UiOverlayPass pass3;
    uint64_t setupScopeId = 10000u;

    if (step.IsOk()) {
        step = pipeline.Initialize(alloc, 16u, 128u);
    }
    if (step.IsOk()) {
        pass1.res = &res;
        pass1.graphics = &pass1Graphics;
        pass1.batcher = &pass1Batcher;
        pass2.res = &res;
        pass2.graphics = &pass2Graphics;
        pass2.batcher = &pass2Batcher;
        pass3.res = &res;
        pass3.graphics = &pass3Graphics;
        pass3.batcher = &pass3Batcher;

        // Register out of slot order intentionally to prove deterministic PassSlot ordering.
        step = pipeline.RegisterPass(&pass3);
        if (step.IsOk()) {
            step = pipeline.RegisterPass(&pass1);
        }
        if (step.IsOk()) {
            step = pipeline.RegisterPass(&pass2);
        }
    }

    // Synchronize tracker initial state for already-uploaded textures and GPU buffers.
    if (step.IsOk()) {
        rhi::ResourceStateTracker& tracker = pipeline.StateTracker();
        step = MarkTextureCopyDstInTracker(device, tracker, res.atlasATex, setupScopeId);
        if (step.IsOk()) {
            step = MarkTextureCopyDstInTracker(device, tracker, res.atlasBTex, setupScopeId);
        }
        const Span<const render::DrawBatch2D> uiBatches = pass3Batcher.Batches();
        for (size_t i = 0; step.IsOk() && i < uiBatches.Size(); ++i) {
            step = MarkTextureCopyDstInTracker(device, tracker, uiBatches[i].textureSlots[0], setupScopeId);
        }
        const rhi::BufferHandle allBufs[8] = {
            res.pass1Bufs.instanceBuf, res.pass1Bufs.meshVertBuf, res.pass1Bufs.meshIdx16Buf,
            res.pass2Bufs.instanceBuf, res.pass2Bufs.meshVertBuf, res.pass2Bufs.meshIdx16Buf,
            res.pass3Bufs.meshVertBuf, res.pass3Bufs.meshIdx16Buf,
        };
        for (size_t i = 0; step.IsOk() && i < 8u; ++i) {
            step = MarkBufferValidInTracker(device, tracker, allBufs[i], setupScopeId);
        }
    }

    // 1. Reference 3-Pass RenderGraph frame capture (slot 0, cold compile).
    GraphRunSummary refSummary{};
    if (step.IsOk()) {
        step = ExecuteValidGraphAndSubmit(device, res, pipeline, pass1, pass2, pass3, alloc, "reference", 0u,
                                          clockNowNs, refSummary);
    }
    if (step.IsOk()) {
        step = readback(device, res.finalRtTex, Span<uint8_t>(gImages[0], kImageBytes));
        if (step.IsOk()) {
            step = MarkTextureCopySrcInTracker(pipeline.StateTracker(), res.finalRtTex, setupScopeId);
        }
    }

    // 2. Cached Plan Hit frame (frame 1): reuses pass order & dependency graph with 0 recompiles and 0 pixel diff!
    GraphRunSummary cachedSummary{};
    if (step.IsOk()) {
        step = ExecuteValidGraphAndSubmit(device, res, pipeline, pass1, pass2, pass3, alloc, "cached_ref", 1u,
                                          clockNowNs, cachedSummary);
        if (step.IsOk() && (!pipeline.LastPlanStats().cacheHit || pipeline.LastPlanStats().recompileCount != 1u)) {
            step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03"),
                                               StringView("expected frame plan cache hit on cached_ref"), 10u});
        }
    }
    if (step.IsOk()) {
        step = readback(device, res.finalRtTex, Span<uint8_t>(gImages[1], kImageBytes));
        if (step.IsOk()) {
            step = MarkTextureCopySrcInTracker(pipeline.StateTracker(), res.finalRtTex, setupScopeId);
        }
        if (step.IsOk() && memcmp(gImages[0], gImages[1], kImageBytes) != 0) {
            step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03"),
                                               StringView("cached_ref frame pixels differed from reference"), 11u});
        }
    }

    // 3. Negative checks in the SAME session (all docs/renderer-2d.md §6.1 cases):
    //    every item MUST identify failedPass, emit 0 submits / 0 GPU commands / 0 WriteBuffers, and preserve state.
    if (step.IsOk()) {
        bool negOk = true;

        // Neg 1: Pass 1 omits scene_rt write declaration.
        pass1.omitSceneRtWrite = true;
        negOk = RunNegativeGraphCheck("neg_omit_scene_rt_write", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "SceneOffscreenPass", ErrorCode::InvalidState, false, false) &&
                negOk;
        pass1.omitSceneRtWrite = false;

        // Neg 2: Pass 2 omits scene_rt sampled read declaration.
        pass2.omitSceneRtRead = true;
        negOk = RunNegativeGraphCheck("neg_omit_scene_rt_read", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "CompositeScissorPass", ErrorCode::InvalidState, false, false) &&
                negOk;
        pass2.omitSceneRtRead = false;

        // Neg 3: Pass 3 omits final_rt read/write declaration (omit last-pass read/write).
        pass3.omitFinalRtRw = true;
        negOk = RunNegativeGraphCheck("neg_omit_final_rt_rw", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "UiOverlayPass", ErrorCode::InvalidState, false, false) &&
                negOk;
        pass3.omitFinalRtRw = false;

        // Neg 4: Pass 3 omits sampled UI texture read declaration (omit last-pass sampled read).
        pass3.omitUiTexRead = true;
        negOk = RunNegativeGraphCheck("neg_omit_last_pass_ui_tex_read", device, res, pipeline, pass1, pass2, pass3,
                                      alloc, "UiOverlayPass", ErrorCode::InvalidState, false, false) &&
                negOk;
        pass3.omitUiTexRead = false;

        // Neg 5: Pass 2 reads uninitialized scene_rt without a writer pass (rejected before Execute).
        pass1.enabled = false;
        pass3.enabled = false;
        pass2.useUninitSceneRt = true;
        pass2.graphics = &pass2UninitGraphics;
        pass2.batcher = &pass2UninitBatcher;
        negOk = RunNegativeGraphCheck("neg_uninit_scene_rt_read", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "CompositeScissorPass", ErrorCode::InvalidState, true, true) &&
                negOk;
        pass2.graphics = &pass2Graphics;
        pass2.batcher = &pass2Batcher;
        pass2.useUninitSceneRt = false;
        pass1.enabled = true;
        pass3.enabled = true;

        // Neg 6: Disable first clear then Load uninitialized attachment (rejected before Execute).
        pass1.enabled = false;
        pass3.enabled = false;
        pass2.loadUninitTargetInsteadOfClear = true;
        negOk = RunNegativeGraphCheck("neg_disable_first_clear_then_load", device, res, pipeline, pass1, pass2, pass3,
                                      alloc, "CompositeScissorPass", ErrorCode::InvalidState, true, true) &&
                negOk;
        pass2.loadUninitTargetInsteadOfClear = false;
        pass1.enabled = true;
        pass3.enabled = true;

        // Neg 7: Same-pass attachment + sampled texture feedback loop (rejected before Execute).
        pass2.injectAttachmentFeedback = true;
        negOk = RunNegativeGraphCheck("neg_attachment_feedback_loop", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "CompositeScissorPass", ErrorCode::InvalidState, true, true) &&
                negOk;
        pass2.injectAttachmentFeedback = false;

        // Neg 8: Wrong buffer byte range (declares [0, 4) while DrawIndexed reads full index range).
        pass1.wrongBufferByteRange = true;
        negOk = RunNegativeGraphCheck("neg_wrong_buffer_byte_range", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "SceneOffscreenPass", ErrorCode::InvalidState, false, true) &&
                negOk;
        pass1.wrongBufferByteRange = false;

        // Neg 9: Store/Discard bidirectional flag conflict (StoreOp::Store with discardContents=true).
        pass1.storeDiscardConflict = true;
        negOk = RunNegativeGraphCheck("neg_store_discard_conflict", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "SceneOffscreenPass", ErrorCode::InvalidArgument, true, true) &&
                negOk;
        pass1.storeDiscardConflict = false;

        // Neg 10: StoreOp::Discard followed by next-pass sample read (rejected before Execute).
        pass1.discardSceneRtStore = true;
        negOk = RunNegativeGraphCheck("neg_discard_then_read", device, res, pipeline, pass1, pass2, pass3, alloc,
                                      "CompositeScissorPass", ErrorCode::InvalidState, true, true) &&
                negOk;
        pass1.discardSceneRtStore = false;

        // Neg 11: Destroy a texture referenced by the cached plan -> next Render rejected BEFORE Execute -> recreate!
        const uint64_t destroyedSceneRtRaw = res.sceneRtTex.value;
        const Result<void> droppedSceneRt = res.DestroySceneRtAndDependentBindGroups();
        if (droppedSceneRt.IsErr()) {
            negOk = false;
        } else {
            pass1.overrideSceneRtHandle = destroyedSceneRtRaw;
            pass2.overrideSceneRtHandle = destroyedSceneRtRaw;
            negOk = RunNegativeGraphCheck("neg_destroyed_cached_texture", device, res, pipeline, pass1, pass2, pass3,
                                          alloc, "SceneOffscreenPass", ErrorCode::InvalidHandle, true, true) &&
                    negOk;
            pass1.overrideSceneRtHandle = 0u;
            pass2.overrideSceneRtHandle = 0u;
            const Result<void> rebuiltSceneRt = res.RecreateSceneRtAndDependentBindGroups();
            if (rebuiltSceneRt.IsErr()) {
                negOk = false;
            } else {
                // Rebuild Pass 2 batcher so DrawItem2D::sourceTexture references the new live sceneRtTex handle.
                if (BuildPass2CompositeFrame(res, false, alloc, pass2Graphics, pass2Batcher).IsErr()) {
                    negOk = false;
                }
            }
        }

        // 4. Segmented 2nd-segment Submit failure: only Segment 0 token valid, partial frame NOT presented,
        //    invalidated final_rt rejects Load until re-cleared!
        negOk = RunSegmentedSecondSubmitFailureCheck(device, res, pipeline, pass1, pass2, pass3, alloc, clockNowNs) &&
                negOk;

        // 4b. G08 RenderCore checks: pass merge vs unmerged 0-diff + empty clear, dead-pass culling,
        //     4 KiB / 48B planned write + 96B read preflight, diagnostic-edge toggle parity, cache-hit recheck.
        negOk = RunG08HardwareChecks(device, res, alloc, readback) && negOk;

        if (!negOk) {
            step = Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Wire03"), StringView("negative/segmented check failed"), 1u});
        }
    }

    // 5. Same-session fix & full recovery retry (slot 1): declarations & scene_rt restored -> rebuild & submit -> 0 pixel diff!
    GraphRunSummary retrySummary{};
    if (step.IsOk()) {
        step = ExecuteValidGraphAndSubmit(device, res, pipeline, pass1, pass2, pass3, alloc, "retry", 2u, clockNowNs,
                                          retrySummary);
    }
    if (step.IsOk()) {
        step = readback(device, res.finalRtTex, Span<uint8_t>(gImages[1], kImageBytes));
    }
    if (step.IsOk() && memcmp(gImages[0], gImages[1], kImageBytes) != 0) {
        step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Wire03"),
                                           StringView("retry frame pixels differed from reference frame"), 2u});
    }

    // Clean teardown: release UI bindGroups/views first so RmlUi textures have 0 refs,
    // then shut down UiSystem, then release remaining SceneResources.
    const Result<void> uiReleased = res.ReleaseUiBindings();
    uiSys.Shutdown();
    const Result<void> released = res.Release();
    if (step.IsErr()) {
        return step;
    }
    if (uiReleased.IsErr()) {
        return uiReleased;
    }
    return released;
}

} // namespace nova::wire03_rendergraph_2d
