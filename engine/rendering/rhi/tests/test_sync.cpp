#include <utility>

#include "test_harness.hpp"

namespace nova::rhi::test {

namespace {

[[nodiscard]] NormalizedTextureDesc ColorTextureInfo() noexcept {
    NormalizedTextureDesc desc;
    desc.dimension = TextureDimension::Dim2D;
    desc.format = Format::RGBA8Unorm;
    desc.extent = Extent3D{16, 16, 1};
    desc.mipLevels = 4;
    desc.arrayLayers = 2;
    desc.sampleCount = 1;
    desc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopyDst |
                 TextureUsage::CopySrc;
    return desc;
}

[[nodiscard]] NormalizedTextureDesc DepthTextureInfo() noexcept {
    NormalizedTextureDesc desc;
    desc.dimension = TextureDimension::Dim2D;
    desc.format = Format::D32Float;
    desc.extent = Extent3D{16, 16, 1};
    desc.mipLevels = 1;
    desc.arrayLayers = 1;
    desc.sampleCount = 1;
    desc.usage = TextureUsage::DepthStencilAttachment | TextureUsage::Sampled;
    return desc;
}

[[nodiscard]] bool SetupTracker(ResourceStateTracker& tracker, AllocatorContext allocator) {
    if (tracker.Initialize(allocator, 64).IsErr()) {
        return false;
    }
    if (tracker.RegisterBuffer(0x1001, 256).IsErr()) {
        return false;
    }
    if (tracker.RegisterTexture(0x2001, ColorTextureInfo()).IsErr()) {
        return false;
    }
    if (tracker.RegisterTexture(0x2002, DepthTextureInfo()).IsErr()) {
        return false;
    }
    return true;
}

[[nodiscard]] ResourceUse TextureColorUse(u64 handle, u32 mip, u32 layer, PipelineStage stage, AccessFlags access,
                                          ResourceLayout layout, bool writes, bool needsOld, bool fullCoverage,
                                          bool initializes) noexcept {
    return MakeTextureUse(handle, mip, 1, layer, 1, TextureAspect::Color, stage, access, layout, writes, needsOld,
                          fullCoverage, initializes, false);
}

void Sync01SubresourceTrackingAndOverlap(TestContext& context) {
    TestAllocator allocator;
    {
        ResourceStateTracker tracker;
        NOVA_CHECK(context, SetupTracker(tracker, allocator.Context()));
        NOVA_CHECK(context, tracker.BufferCount() == 1 && tracker.TextureCount() == 2);
        NOVA_CHECK(context, !tracker.RegisterBuffer(0x1001, 256).IsOk());
        NOVA_CHECK(context, !tracker.RegisterBuffer(0, 10).IsOk());
        NOVA_CHECK(context, !tracker.RegisterTexture(0x2001, ColorTextureInfo()).IsOk());
        NOVA_CHECK(context, tracker.HasResource(ResourceKind::Buffer, 0x1001) &&
                                   tracker.HasResource(ResourceKind::Texture, 0x2001) &&
                                   !tracker.HasResource(ResourceKind::Texture, 0x9999));
        // Partial buffer upload does not make unwritten bytes readable.
        const ResourceUse partialWrite =
                MakeBufferUse(0x1001, 0, 64, PipelineStage::Transfer, AccessFlags::TransferWrite,
                              ResourceLayout::Undefined, true, false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk());
        NOVA_CHECK(context, tracker.RecordUse(partialWrite).IsOk());
        NOVA_CHECK(context, tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().IsEmpty());
        const Result<bool> partialRange = tracker.IsBufferRangeValid(0x1001, 0, 64);
        NOVA_CHECK(context, partialRange.IsOk() && partialRange.Value());
        const Result<bool> wholeAfterPartial = tracker.IsBufferRangeValid(0x1001, 0, 0);
        NOVA_CHECK(context, wholeAfterPartial.IsOk() && !wholeAfterPartial.Value());
        const ResourceUse wholeRead =
                MakeBufferUse(0x1001, 0, 0, PipelineStage::VertexInput, AccessFlags::VertexBufferRead,
                              ResourceLayout::Undefined, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk());
        NOVA_CHECK(context, tracker.RecordUse(wholeRead).IsOk());
        const Result<void> uninitialized = tracker.EndScope();
        NOVA_CHECK(context, uninitialized.IsErr() && uninitialized.Code() == ErrorCode::InvalidState &&
                                   uninitialized.GetError().position == 1);
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.IsScopeActive() == false && tracker.PendingUseCount() == 0 &&
                                   tracker.AbortCount() == 1);
        NOVA_CHECK(context, tracker.IsBufferRangeValid(0x1001, 0, 64).Value() == false);
        NOVA_CHECK(context, tracker.IsBufferRangeValid(0x1001, 0, 0).Value() == false);
        const ResourceUse wholeWrite =
                MakeBufferUse(0x1001, 0, 0, PipelineStage::Transfer, AccessFlags::TransferWrite,
                              ResourceLayout::Undefined, true, false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(wholeWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.IsBufferRangeValid(0x1001, 0, 0).Value());
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.CommitCount() == 1);
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(wholeRead).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().Size() == 1);
        tracker.CommitSubmission();

        // Independent mip/layer subresources.
        const ResourceUse mip0Layer0 = TextureColorUse(0x2001, 0, 0, PipelineStage::Transfer,
                                                       AccessFlags::TransferWrite, ResourceLayout::CopyDst, true,
                                                       false, true, true);
        const ResourceUse mip1Layer0 = TextureColorUse(0x2001, 1, 0, PipelineStage::Transfer,
                                                       AccessFlags::TransferWrite, ResourceLayout::CopyDst, true,
                                                       false, true, true);
        const ResourceUse mip0Layer1 = TextureColorUse(0x2001, 0, 1, PipelineStage::Transfer,
                                                       AccessFlags::TransferWrite, ResourceLayout::CopyDst, true,
                                                       false, true, true);
        const ResourceUse readMip0Layer0 =
                TextureColorUse(0x2001, 0, 0, PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                ResourceLayout::ShaderReadOnly, false, true, false, false);
        for (const ResourceUse* use : {&mip0Layer0, &mip1Layer0, &mip0Layer1}) {
            NOVA_CHECK(context, tracker.BeginScope(10).IsOk() && tracker.RecordUse(*use).IsOk() &&
                                       tracker.EndScope().IsOk());
            tracker.CommitSubmission();
        }
        NOVA_CHECK(context, tracker.BeginScope(11).IsOk() && tracker.RecordUse(readMip0Layer0).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        const Result<ResourceSnapshot> snapshot00 = tracker.Query(ResourceKind::Texture, 0x2001, 0, 0,
                                                                  TextureAspect::Color);
        const Result<ResourceSnapshot> snapshot10 = tracker.Query(ResourceKind::Texture, 0x2001, 1, 0,
                                                                  TextureAspect::Color);
        const Result<ResourceSnapshot> snapshot01 = tracker.Query(ResourceKind::Texture, 0x2001, 0, 1,
                                                                  TextureAspect::Color);
        NOVA_CHECK(context, snapshot00.IsOk() && snapshot00.Value().layout == ResourceLayout::ShaderReadOnly &&
                                   snapshot00.Value().contentsValid && snapshot00.Value().hasReaders &&
                                   !snapshot00.Value().lastWasWrite);
        NOVA_CHECK(context, snapshot10.IsOk() && snapshot10.Value().layout == ResourceLayout::CopyDst &&
                                   snapshot10.Value().contentsValid && snapshot10.Value().lastWasWrite);
        NOVA_CHECK(context, snapshot01.IsOk() && snapshot01.Value().layout == ResourceLayout::CopyDst &&
                                   snapshot01.Value().contentsValid);
        NOVA_CHECK(context, tracker.BeginScope(12).IsOk() && tracker.RecordUse(mip1Layer0).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.BeginScope(13).IsOk() && tracker.RecordUse(mip0Layer1).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        const ResourceUse unwrittenRead =
                TextureColorUse(0x2001, 1, 1, PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(14).IsOk() && tracker.RecordUse(unwrittenRead).IsOk());
        const Result<void> missingSubresource = tracker.EndScope();
        NOVA_CHECK(context, missingSubresource.IsErr() && missingSubresource.Code() == ErrorCode::InvalidState);
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.Query(ResourceKind::Texture, 0x2001, 0, 0).Value().layout ==
                                   ResourceLayout::ShaderReadOnly);

        // Same-scope overlap (feedback loop / conflicting access) is rejected.
        NOVA_CHECK(context, tracker.BeginScope(20).IsOk());
        const ResourceUse attach =
                TextureColorUse(0x2001, 0, 0, PipelineStage::ColorAttachmentOutput,
                                AccessFlags::ColorAttachmentWrite, ResourceLayout::ColorAttachment, true, false,
                                true, true);
        const ResourceUse sample = TextureColorUse(0x2001, 0, 0, PipelineStage::FragmentShader,
                                                   AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly,
                                                   false, true, false, false);
        NOVA_CHECK(context, tracker.RecordUse(attach).IsOk());
        const Result<void> overlap = tracker.RecordUse(sample);
        NOVA_CHECK(context, overlap.IsErr() && overlap.Code() == ErrorCode::InvalidState &&
                                   tracker.PendingUseCount() == 1);
        tracker.AbortSubmission();
        // Disjoint texture subresources in one scope are allowed.
        NOVA_CHECK(context, tracker.BeginScope(21).IsOk());
        NOVA_CHECK(context, tracker.RecordUse(TextureColorUse(0x2001, 2, 0, PipelineStage::Transfer,
                                                              AccessFlags::TransferWrite,
                                                              ResourceLayout::CopyDst, true, false, true, true))
                                   .IsOk());
        NOVA_CHECK(context, tracker.RecordUse(readMip0Layer0).IsOk());
        NOVA_CHECK(context, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        // Buffer overlap and range errors.
        NOVA_CHECK(context, tracker.BeginScope(30).IsOk());
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 0, 64, PipelineStage::Transfer,
                                                            AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                            true, false, false, false))
                                   .IsOk());
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 32, 32, PipelineStage::VertexInput,
                                                            AccessFlags::VertexBufferRead,
                                                            ResourceLayout::Undefined, false, true, false, false))
                                   .Code() == ErrorCode::InvalidState);
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.BeginScope(31).IsOk());
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 0, 64, PipelineStage::VertexInput,
                                                            AccessFlags::VertexBufferRead, ResourceLayout::Undefined,
                                                            false, true, false, false))
                                   .IsOk());
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 128, 64, PipelineStage::Transfer,
                                                            AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                            true, false, false, false))
                                   .IsOk());
        NOVA_CHECK(context, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        // Structural errors and undeclared usages.
        NOVA_CHECK(context, tracker.RecordUse(wholeRead).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, tracker.EndScope().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, tracker.BeginScope(40).IsOk());
        NOVA_CHECK(context, tracker.BeginScope(41).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 0, 0, PipelineStage::None,
                                                            AccessFlags::VertexBufferRead, ResourceLayout::Undefined,
                                                            false, true, false, false))
                                   .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 0, 0, PipelineStage::VertexInput,
                                                            AccessFlags::None, ResourceLayout::Undefined, false, true,
                                                            false, false))
                                   .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 0, 0, PipelineStage::VertexInput,
                                                            AccessFlags::SampledTextureRead,
                                                            ResourceLayout::Undefined, true, false, false, false))
                                   .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x9999, 0, 0, PipelineStage::VertexInput,
                                                            AccessFlags::VertexBufferRead, ResourceLayout::Undefined,
                                                            false, true, false, false))
                                   .Code() == ErrorCode::NotFound);
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 250, 16, PipelineStage::VertexInput,
                                                            AccessFlags::VertexBufferRead, ResourceLayout::Undefined,
                                                            false, true, false, false))
                                   .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeTextureUse(0x2001, 0, 1, 0, 1, TextureAspect::Color,
                                                             PipelineStage::FragmentShader,
                                                             AccessFlags::SampledTextureRead,
                                                             ResourceLayout::Undefined, false, true, false, false, false))
                                   .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeTextureUse(0x2001, 4, 1, 0, 1, TextureAspect::Color,
                                                             PipelineStage::FragmentShader,
                                                             AccessFlags::SampledTextureRead,
                                                             ResourceLayout::ShaderReadOnly, false, true, false, false,
                                                             false))
                                   .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeTextureUse(0x2001, 0, 1, 0, 1, TextureAspect::Depth,
                                                             PipelineStage::FragmentShader,
                                                             AccessFlags::SampledTextureRead,
                                                             ResourceLayout::ShaderReadOnly, false, true, false, false,
                                                             false))
                                   .Code() == ErrorCode::InvalidArgument);
        tracker.AbortSubmission();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Sync02TransitionsAndMinimalBarriers(TestContext& context) {
    TestAllocator allocator;
    {
        ResourceStateTracker tracker;
        NOVA_CHECK(context, SetupTracker(tracker, allocator.Context()));
        const ResourceUse bufferWrite = MakeBufferUse(0x1001, 0, 0, PipelineStage::Transfer,
                                                      AccessFlags::TransferWrite, ResourceLayout::Undefined, true,
                                                      false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk() && tracker.RecordUse(bufferWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().IsEmpty());
        tracker.CommitSubmission();
        const ResourceUse vertexRead = MakeBufferUse(0x1001, 0, 0, PipelineStage::VertexInput,
                                                     AccessFlags::VertexBufferRead, ResourceLayout::Undefined, false,
                                                     true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk() && tracker.RecordUse(vertexRead).IsOk() &&
                                   tracker.EndScope().IsOk());
        Span<const Barrier> barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1);
        if (barriers.Size() == 1) {
            const Barrier& barrier = barriers[0];
            NOVA_CHECK(context, barrier.kind == ResourceKind::Buffer && barrier.handle == 0x1001 &&
                                       barrier.bufferOffset == 0 && barrier.bufferSize == 256 &&
                                       barrier.srcStageMask == PipelineStage::Transfer &&
                                       barrier.srcAccessMask == AccessFlags::TransferWrite &&
                                       barrier.dstStageMask == PipelineStage::AllCommands &&
                                       barrier.dstAccessMask == AccessFlags::MemoryRead);
        }
        tracker.CommitSubmission();
        const ResourceUse fragmentRead = MakeBufferUse(0x1001, 0, 0, PipelineStage::FragmentShader,
                                                       AccessFlags::UniformRead, ResourceLayout::Undefined, false,
                                                       true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(fragmentRead).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().IsEmpty());
        const Result<ResourceSnapshot> mergedRead =
                tracker.Query(ResourceKind::Buffer, 0x1001);
        NOVA_CHECK(context, mergedRead.IsOk() && mergedRead.Value().hasReaders &&
                                   !mergedRead.Value().lastWasWrite &&
                                   mergedRead.Value().frontierStages == (PipelineStage::VertexInput |
                                                                         PipelineStage::FragmentShader) &&
                                   mergedRead.Value().frontierAccess ==
                                           (AccessFlags::VertexBufferRead | AccessFlags::UniformRead));
        tracker.CommitSubmission();
        const ResourceUse writeAfterReaders = MakeBufferUse(0x1001, 0, 64, PipelineStage::Transfer,
                                                            AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                            true, false, false, false);
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(writeAfterReaders).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1);
        if (barriers.Size() == 1) {
            const Barrier& barrier = barriers[0];
            NOVA_CHECK(context, barrier.bufferOffset == 0 && barrier.bufferSize == 64 &&
                                       barrier.srcStageMask ==
                                               (PipelineStage::VertexInput | PipelineStage::FragmentShader) &&
                                       barrier.srcAccessMask ==
                                               (AccessFlags::VertexBufferRead | AccessFlags::UniformRead) &&
                                       barrier.dstStageMask == PipelineStage::Transfer &&
                                       barrier.dstAccessMask == AccessFlags::TransferWrite);
        }
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.BeginScope(5).IsOk() && tracker.RecordUse(writeAfterReaders).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1 &&
                                   barriers[0].srcStageMask == PipelineStage::Transfer &&
                                   barriers[0].srcAccessMask == AccessFlags::TransferWrite &&
                                   barriers[0].dstStageMask == PipelineStage::Transfer &&
                                   barriers[0].dstAccessMask == AccessFlags::TransferWrite);
        tracker.CommitSubmission();

        // Texture layout transitions and exact masks.
        const ResourceUse copyWrite = TextureColorUse(0x2001, 0, 0, PipelineStage::Transfer,
                                                      AccessFlags::TransferWrite, ResourceLayout::CopyDst, true,
                                                      false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(10).IsOk() && tracker.RecordUse(copyWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1);
        if (barriers.Size() == 1) {
            const Barrier& barrier = barriers[0];
            NOVA_CHECK(context, barrier.kind == ResourceKind::Texture && barrier.handle == 0x2001 &&
                                       barrier.baseMipLevel == 0 && barrier.mipLevelCount == 1 &&
                                       barrier.baseArrayLayer == 0 && barrier.layerCount == 1 &&
                                       barrier.aspect == TextureAspect::Color &&
                                       barrier.srcStageMask == PipelineStage::TopOfPipe &&
                                       barrier.srcAccessMask == AccessFlags::None &&
                                       barrier.dstStageMask == PipelineStage::Transfer &&
                                       barrier.dstAccessMask == AccessFlags::TransferWrite &&
                                       barrier.oldLayout == ResourceLayout::Undefined &&
                                       barrier.newLayout == ResourceLayout::CopyDst);
        }
        tracker.CommitSubmission();
        const ResourceUse sampled = TextureColorUse(0x2001, 0, 0, PipelineStage::FragmentShader,
                                                    AccessFlags::SampledTextureRead,
                                                    ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(11).IsOk() && tracker.RecordUse(sampled).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1);
        if (barriers.Size() == 1) {
            const Barrier& barrier = barriers[0];
            NOVA_CHECK(context, barrier.srcStageMask == PipelineStage::Transfer &&
                                       barrier.srcAccessMask == AccessFlags::TransferWrite &&
                                       barrier.dstStageMask == PipelineStage::AllCommands &&
                                       barrier.dstAccessMask == AccessFlags::MemoryRead &&
                                       barrier.oldLayout == ResourceLayout::CopyDst &&
                                       barrier.newLayout == ResourceLayout::ShaderReadOnly);
        }
        tracker.CommitSubmission();
        const ResourceUse vertexSample = TextureColorUse(0x2001, 0, 0, PipelineStage::VertexShader,
                                                         AccessFlags::SampledTextureRead,
                                                         ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(12).IsOk() && tracker.RecordUse(vertexSample).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().IsEmpty());
        tracker.CommitSubmission();
        const ResourceUse generalRead = TextureColorUse(0x2001, 0, 0, PipelineStage::ComputeShader,
                                                        AccessFlags::SampledTextureRead, ResourceLayout::General,
                                                        false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(13).IsOk() && tracker.RecordUse(generalRead).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1);
        if (barriers.Size() == 1) {
            const Barrier& barrier = barriers[0];
            NOVA_CHECK(context, barrier.srcStageMask ==
                                               (PipelineStage::FragmentShader | PipelineStage::VertexShader) &&
                                       barrier.dstStageMask == PipelineStage::AllCommands &&
                                       barrier.dstAccessMask == AccessFlags::MemoryRead &&
                                       barrier.oldLayout == ResourceLayout::ShaderReadOnly &&
                                       barrier.newLayout == ResourceLayout::General);
        }
        tracker.CommitSubmission();
        const ResourceUse attachWrite =
                TextureColorUse(0x2001, 0, 0, PipelineStage::ColorAttachmentOutput,
                                AccessFlags::ColorAttachmentWrite, ResourceLayout::ColorAttachment, true, false,
                                true, true);
        NOVA_CHECK(context, tracker.BeginScope(14).IsOk() && tracker.RecordUse(attachWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1);
        if (barriers.Size() == 1) {
            const Barrier& barrier = barriers[0];
            NOVA_CHECK(context, barrier.srcStageMask == PipelineStage::ComputeShader &&
                                       barrier.srcAccessMask == AccessFlags::SampledTextureRead &&
                                       barrier.dstStageMask == PipelineStage::ColorAttachmentOutput &&
                                       barrier.dstAccessMask == AccessFlags::ColorAttachmentWrite &&
                                       barrier.oldLayout == ResourceLayout::General &&
                                       barrier.newLayout == ResourceLayout::ColorAttachment);
        }
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.BeginScope(15).IsOk() && tracker.RecordUse(attachWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        barriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, barriers.Size() == 1 &&
                                   barriers[0].srcStageMask == PipelineStage::ColorAttachmentOutput &&
                                   barriers[0].srcAccessMask == AccessFlags::ColorAttachmentWrite &&
                                   barriers[0].dstStageMask == PipelineStage::ColorAttachmentOutput &&
                                   barriers[0].dstAccessMask == AccessFlags::ColorAttachmentWrite &&
                                   barriers[0].oldLayout == ResourceLayout::ColorAttachment &&
                                   barriers[0].newLayout == ResourceLayout::ColorAttachment);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Sync03MasksVisibilityAndDiagnostics(TestContext& context) {
    TestAllocator allocator;
    {
        ResourceStateTracker tracker;
        NOVA_CHECK(context, SetupTracker(tracker, allocator.Context()));
        const ResourceUse upload = MakeBufferUse(0x1001, 0, 0, PipelineStage::Transfer,
                                                 AccessFlags::TransferWrite, ResourceLayout::Undefined, true, false,
                                                 true, true);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk() && tracker.RecordUse(upload).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        const ResourceUse uniformRead = MakeBufferUse(0x1001, 0, 0, PipelineStage::FragmentShader,
                                                      AccessFlags::UniformRead, ResourceLayout::Undefined, false,
                                                      true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk() && tracker.RecordUse(uniformRead).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> bufferBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, bufferBarriers.Size() == 1 &&
                                   bufferBarriers[0].srcStageMask == PipelineStage::Transfer &&
                                   bufferBarriers[0].srcAccessMask == AccessFlags::TransferWrite &&
                                   bufferBarriers[0].dstStageMask == PipelineStage::AllCommands &&
                                   bufferBarriers[0].dstAccessMask == AccessFlags::MemoryRead);
        tracker.CommitSubmission();
        const ResourceUse copyWrite = TextureColorUse(0x2001, 0, 0, PipelineStage::Transfer,
                                                      AccessFlags::TransferWrite, ResourceLayout::CopyDst, true,
                                                      false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(copyWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        const ResourceUse sample = TextureColorUse(0x2001, 0, 0, PipelineStage::FragmentShader,
                                                   AccessFlags::SampledTextureRead,
                                                   ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(sample).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> textureBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, textureBarriers.Size() == 1 &&
                                   textureBarriers[0].oldLayout == ResourceLayout::CopyDst &&
                                   textureBarriers[0].newLayout == ResourceLayout::ShaderReadOnly &&
                                   textureBarriers[0].srcAccessMask == AccessFlags::TransferWrite &&
                                   textureBarriers[0].dstAccessMask == AccessFlags::MemoryRead &&
                                   textureBarriers[0].dstStageMask == PipelineStage::AllCommands);
        tracker.CommitSubmission();
        const Result<ResourceSnapshot> visible =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color);
        NOVA_CHECK(context, visible.IsOk() &&
                                   visible.Value().frontierStages == PipelineStage::FragmentShader &&
                                   visible.Value().frontierAccess == AccessFlags::SampledTextureRead &&
                                   visible.Value().layout == ResourceLayout::ShaderReadOnly &&
                                   visible.Value().hasReaders && !visible.Value().lastWasWrite &&
                                   visible.Value().contentsValid);

        NOVA_CHECK(context, tracker.BeginScope(5).IsOk());
        const Error missingStage =
                tracker.RecordUse(MakeBufferUse(0x1001, 0, 0, PipelineStage::None, AccessFlags::UniformRead,
                                                ResourceLayout::Undefined, false, true, false, false))
                        .GetError();
        NOVA_CHECK(context, missingStage.code == ErrorCode::InvalidArgument && missingStage.position == 2);
        NOVA_CHECK(context, tracker.RecordUse(MakeBufferUse(0x1001, 0, 0, PipelineStage::FragmentShader,
                                                            AccessFlags::None, ResourceLayout::Undefined, false, true,
                                                            false, false))
                                   .GetError().code == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeTextureUse(0x2001, 0, 1, 0, 1, TextureAspect::Color,
                                                             PipelineStage::FragmentShader,
                                                             AccessFlags::SampledTextureRead,
                                                             ResourceLayout::Undefined, false, true, false, false, false))
                                   .GetError().code == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeTextureUse(0x2001, 0, 1, 0, 1, TextureAspect::Color,
                                                             PipelineStage::VertexShader, AccessFlags::SampledTextureRead,
                                                             ResourceLayout::ShaderReadOnly, true, false, true, true,
                                                             false))
                                   .GetError().code == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, tracker.RecordUse(MakeTextureUse(0x9999, 0, 1, 0, 1, TextureAspect::Color,
                                                             PipelineStage::FragmentShader,
                                                             AccessFlags::SampledTextureRead,
                                                             ResourceLayout::ShaderReadOnly, false, true, false, false, false))
                                   .GetError().code == ErrorCode::NotFound);
        NOVA_CHECK(context, tracker.PendingUseCount() == 0);
        tracker.AbortSubmission();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Sync04MergeBarriers(TestContext& context) {
    TestAllocator allocator;
    {
        ResourceStateTracker tracker;
        NOVA_CHECK(context, SetupTracker(tracker, allocator.Context()));
        const ResourceUse mip0 = TextureColorUse(0x2001, 0, 0, PipelineStage::Transfer,
                                                 AccessFlags::TransferWrite, ResourceLayout::CopyDst, true, false,
                                                 true, true);
        const ResourceUse mip1 = TextureColorUse(0x2001, 1, 0, PipelineStage::Transfer,
                                                 AccessFlags::TransferWrite, ResourceLayout::CopyDst, true, false,
                                                 true, true);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk() && tracker.RecordUse(mip0).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk() && tracker.RecordUse(mip1).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> twoBarriers = tracker.Barriers();
        NOVA_CHECK(context, twoBarriers.Size() == 2);
        NOVA_CHECK(context, BarrierCompiler::CanMerge(twoBarriers[0], twoBarriers[1]) &&
                                   !BarrierCompiler::Conflicts(twoBarriers[0], twoBarriers[1]));
        Array<Barrier> merged(allocator.Context());
        NOVA_CHECK(context, BarrierCompiler::Merge(twoBarriers, merged).IsOk());
        NOVA_CHECK(context, merged.Size() == 1);
        if (merged.Size() == 1) {
            const Barrier& barrier = *merged.TryGet(0);
            NOVA_CHECK(context, barrier.kind == ResourceKind::Texture && barrier.handle == 0x2001 &&
                                       barrier.baseMipLevel == 0 && barrier.mipLevelCount == 2 &&
                                       barrier.baseArrayLayer == 0 && barrier.layerCount == 1 &&
                                       barrier.oldLayout == ResourceLayout::Undefined &&
                                       barrier.newLayout == ResourceLayout::CopyDst &&
                                       barrier.dstStageMask == PipelineStage::Transfer);
        }
        // Batch merged vs per-item application yields the same final states.
        ResourceLayout mergedState[4] = {};
        ResourceLayout sequentialState[4] = {};
        auto applyTexture = [](ResourceLayout* state, const Barrier& barrier) {
            for (u32 mip = barrier.baseMipLevel; mip < barrier.baseMipLevel + barrier.mipLevelCount; ++mip) {
                state[mip] = barrier.newLayout;
            }
        };
        for (size_t i = 0; i < merged.Size(); ++i) {
            applyTexture(mergedState, *merged.TryGet(i));
        }
        for (size_t i = 0; i < twoBarriers.Size(); ++i) {
            applyTexture(sequentialState, twoBarriers[i]);
        }
        NOVA_CHECK(context, mergedState[0] == ResourceLayout::CopyDst &&
                                   mergedState[1] == ResourceLayout::CopyDst);
        NOVA_CHECK(context, mergedState[0] == sequentialState[0] &&
                                   mergedState[1] == sequentialState[1] &&
                                   mergedState[2] == sequentialState[2] &&
                                   mergedState[3] == sequentialState[3]);

        const ResourceUse mip3 = TextureColorUse(0x2001, 3, 0, PipelineStage::Transfer,
                                                 AccessFlags::TransferWrite, ResourceLayout::CopyDst, true, false,
                                                 true, true);
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(mip3).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.Barriers().Size() == 3);
        Array<Barrier> nonAdjacent(allocator.Context());
        NOVA_CHECK(context, BarrierCompiler::Merge(tracker.Barriers(), nonAdjacent).IsOk());
        NOVA_CHECK(context, nonAdjacent.Size() == 2);
        const ResourceUse mip2 = TextureColorUse(0x2001, 2, 0, PipelineStage::Transfer,
                                                 AccessFlags::TransferWrite, ResourceLayout::CopyDst, true, false,
                                                 true, true);
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(mip2).IsOk() &&
                                   tracker.EndScope().IsOk());
        Array<Barrier> allAdjacent(allocator.Context());
        NOVA_CHECK(context, BarrierCompiler::Merge(tracker.Barriers(), allAdjacent).IsOk());
        NOVA_CHECK(context, allAdjacent.Size() == 1 && allAdjacent.TryGet(0)->baseMipLevel == 0 &&
                                   allAdjacent.TryGet(0)->mipLevelCount == 4);

        // Conflicting write transitions never merge.
        Barrier b1 = twoBarriers[0];
        Barrier b2 = twoBarriers[0];
        b2.newLayout = ResourceLayout::ColorAttachment;
        b2.dstStageMask = PipelineStage::ColorAttachmentOutput;
        b2.dstAccessMask = AccessFlags::ColorAttachmentWrite;
        NOVA_CHECK(context, !BarrierCompiler::CanMerge(b1, b2));
        NOVA_CHECK(context, BarrierCompiler::Conflicts(b1, b2));
        Barrier conflicting[2] = {b1, b2};
        Array<Barrier> kept(allocator.Context());
        NOVA_CHECK(context, BarrierCompiler::Merge(Span<const Barrier>(conflicting, 2), kept).IsOk());
        NOVA_CHECK(context, kept.Size() == 2);
        Barrier differentDstAccess = b1;
        differentDstAccess.dstAccessMask = AccessFlags::MemoryRead;
        NOVA_CHECK(context, !BarrierCompiler::CanMerge(b1, differentDstAccess));
        NOVA_CHECK(context, BarrierCompiler::Conflicts(b1, differentDstAccess));
        Barrier differentAspect = b1;
        differentAspect.aspect = TextureAspect::Depth;
        NOVA_CHECK(context, !BarrierCompiler::CanMerge(b1, differentAspect));

        // Buffer ranges merge when adjacent and compatible, not across gaps/conflicts.
        Barrier buffer1;
        buffer1.kind = ResourceKind::Buffer;
        buffer1.handle = 0x1001;
        buffer1.bufferOffset = 0;
        buffer1.bufferSize = 64;
        buffer1.srcStageMask = PipelineStage::Transfer;
        buffer1.srcAccessMask = AccessFlags::TransferWrite;
        buffer1.dstStageMask = PipelineStage::AllCommands;
        buffer1.dstAccessMask = AccessFlags::MemoryRead;
        Barrier buffer2 = buffer1;
        buffer2.bufferOffset = 64;
        buffer2.bufferSize = 64;
        NOVA_CHECK(context, BarrierCompiler::CanMerge(buffer1, buffer2));
        Barrier bufferGap = buffer1;
        bufferGap.bufferOffset = 192;
        bufferGap.bufferSize = 64;
        NOVA_CHECK(context, !BarrierCompiler::CanMerge(buffer1, bufferGap));
        Barrier bufferConflict = buffer1;
        bufferConflict.dstAccessMask = AccessFlags::TransferWrite;
        NOVA_CHECK(context, !BarrierCompiler::CanMerge(buffer1, bufferConflict));
        NOVA_CHECK(context, BarrierCompiler::Conflicts(buffer1, bufferConflict));
        Barrier bufferInputs[2] = {buffer1, buffer2};
        Array<Barrier> mergedBuffers(allocator.Context());
        NOVA_CHECK(context, BarrierCompiler::Merge(Span<const Barrier>(bufferInputs, 2), mergedBuffers).IsOk());
        NOVA_CHECK(context, mergedBuffers.Size() == 1 && mergedBuffers.TryGet(0)->bufferOffset == 0 &&
                                   mergedBuffers.TryGet(0)->bufferSize == 128);
        NOVA_CHECK(context, mergedBuffers.TryGet(0)->srcStageMask == buffer1.srcStageMask &&
                                   mergedBuffers.TryGet(0)->dstAccessMask == buffer1.dstAccessMask);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Sync05CandidateStateCommitAbort(TestContext& context) {
    TestAllocator allocator;
    {
        ResourceStateTracker tracker;
        NOVA_CHECK(context, SetupTracker(tracker, allocator.Context()));
        const ResourceUse copyWrite = TextureColorUse(0x2001, 0, 0, PipelineStage::Transfer,
                                                      AccessFlags::TransferWrite, ResourceLayout::CopyDst, true,
                                                      false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk() && tracker.RecordUse(copyWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> firstBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, firstBarriers.Size() == 1);
        const Barrier firstBarrier = firstBarriers[0];
        const Result<ResourceSnapshot> candidateAfterWrite =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, true);
        const Result<ResourceSnapshot> committedBeforeCommit =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, candidateAfterWrite.IsOk() &&
                                   candidateAfterWrite.Value().layout == ResourceLayout::CopyDst &&
                                   candidateAfterWrite.Value().contentsValid &&
                                   candidateAfterWrite.Value().lastWasWrite);
        NOVA_CHECK(context, committedBeforeCommit.IsOk() &&
                                   committedBeforeCommit.Value().layout == ResourceLayout::Undefined &&
                                   !committedBeforeCommit.Value().contentsValid &&
                                   !committedBeforeCommit.Value().lastWasWrite);
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.AbortCount() == 1 && tracker.CommitCount() == 0);
        const Result<ResourceSnapshot> candidateAfterAbort =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, true);
        NOVA_CHECK(context, candidateAfterAbort.IsOk() &&
                                   candidateAfterAbort.Value().layout == ResourceLayout::Undefined &&
                                   !candidateAfterAbort.Value().contentsValid);
        NOVA_CHECK(context, tracker.Barriers().IsEmpty());
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk() && tracker.RecordUse(copyWrite).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().Size() == 1 &&
                                   BarriersEqual(tracker.LastScopeBarriers()[0], firstBarrier));
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.CommitCount() == 1 && tracker.Barriers().IsEmpty());
        const Result<ResourceSnapshot> committedAfterCommit =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, committedAfterCommit.IsOk() &&
                                   committedAfterCommit.Value().layout == ResourceLayout::CopyDst &&
                                   committedAfterCommit.Value().contentsValid &&
                                   committedAfterCommit.Value().lastWasWrite);

        // Read scope: failed submission keeps old state; retry produces identical barriers.
        const ResourceUse sample = TextureColorUse(0x2001, 0, 0, PipelineStage::FragmentShader,
                                                   AccessFlags::SampledTextureRead,
                                                   ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(sample).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> readBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, readBarriers.Size() == 1);
        const Barrier readBarrier = readBarriers[0];
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.AbortCount() == 2);
        const Result<ResourceSnapshot> candidateAfterReadAbort =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, true);
        const Result<ResourceSnapshot> committedAfterReadAbort =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, candidateAfterReadAbort.IsOk() &&
                                   candidateAfterReadAbort.Value().layout == ResourceLayout::CopyDst &&
                                   candidateAfterReadAbort.Value().lastWasWrite &&
                                   !candidateAfterReadAbort.Value().hasReaders);
        NOVA_CHECK(context, committedAfterReadAbort.IsOk() &&
                                   committedAfterReadAbort.Value().layout == ResourceLayout::CopyDst);
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(sample).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().Size() == 1 &&
                                   BarriersEqual(tracker.LastScopeBarriers()[0], readBarrier));
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.CommitCount() == 2);
        const Result<ResourceSnapshot> committedRead =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, committedRead.IsOk() &&
                                   committedRead.Value().layout == ResourceLayout::ShaderReadOnly &&
                                   committedRead.Value().hasReaders && !committedRead.Value().lastWasWrite);

        // Adjacent read follows without redundant barrier; commit updates merged reader frontier.
        const ResourceUse vertexSample = TextureColorUse(0x2001, 0, 0, PipelineStage::VertexShader,
                                                         AccessFlags::SampledTextureRead,
                                                         ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(5).IsOk() && tracker.RecordUse(vertexSample).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().IsEmpty());
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.CommitCount() == 3);
        const Result<ResourceSnapshot> readPair =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, readPair.IsOk() &&
                                   readPair.Value().frontierStages ==
                                           (PipelineStage::FragmentShader | PipelineStage::VertexShader) &&
                                   readPair.Value().hasReaders && readPair.Value().contentsValid);

        // Failed scope (uninitialized read) leaves both candidate and committed intact.
        const ResourceUse unwritten = TextureColorUse(0x2001, 1, 0, PipelineStage::FragmentShader,
                                                      AccessFlags::SampledTextureRead,
                                                      ResourceLayout::ShaderReadOnly, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(6).IsOk() && tracker.RecordUse(unwritten).IsOk());
        const Result<void> failed = tracker.EndScope();
        NOVA_CHECK(context, failed.IsErr() && failed.Code() == ErrorCode::InvalidState);
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.AbortCount() == 3 && tracker.CommitCount() == 3 &&
                                   tracker.PendingUseCount() == 0);
        const Result<ResourceSnapshot> failedCandidate =
                tracker.Query(ResourceKind::Texture, 0x2001, 1, 0, TextureAspect::Color, true);
        const Result<ResourceSnapshot> failedCommitted =
                tracker.Query(ResourceKind::Texture, 0x2001, 1, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, failedCandidate.IsOk() && !failedCandidate.Value().contentsValid &&
                                   failedCandidate.Value().layout == ResourceLayout::Undefined);
        NOVA_CHECK(context, failedCommitted.IsOk() && !failedCommitted.Value().contentsValid &&
                                   failedCommitted.Value().layout == ResourceLayout::Undefined);
        const Result<ResourceSnapshot> mip0Intact =
                tracker.Query(ResourceKind::Texture, 0x2001, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, mip0Intact.IsOk() &&
                                   mip0Intact.Value().layout == ResourceLayout::ShaderReadOnly &&
                                   mip0Intact.Value().hasReaders);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Sync06ExternalTextureWriteFrontier(TestContext& context) {
    TestAllocator allocator;
    {
        ResourceStateTracker tracker;
        NOVA_CHECK(context, SetupTracker(tracker, allocator.Context()));
        const TextureHandle tex{0x2001};
        const TextureHandle depthTex{0x2002};

        // CopyDst external write must seed Transfer/TransferWrite frontier so the first
        // read barrier carries Transfer/TransferWrite (never TopOfPipe/None).
        NOVA_CHECK(context,
                   tracker.MarkExternalTextureRegionWritten(tex, 0, 0, TextureAspect::Color, Origin3D{0, 0, 0},
                                                            Extent3D{16, 16, 1}, ResourceLayout::CopyDst, true)
                           .IsOk());
        const Result<ResourceSnapshot> copySnap =
                tracker.Query(ResourceKind::Texture, tex.value, 0, 0, TextureAspect::Color, false);
        NOVA_CHECK(context, copySnap.IsOk() && copySnap.Value().layout == ResourceLayout::CopyDst &&
                                   copySnap.Value().frontierStages == PipelineStage::Transfer &&
                                   copySnap.Value().frontierAccess == AccessFlags::TransferWrite &&
                                   copySnap.Value().lastWasWrite && !copySnap.Value().hasReaders &&
                                   copySnap.Value().contentsValid);

        const ResourceUse sample = TextureColorUse(tex.value, 0, 0, PipelineStage::FragmentShader,
                                                   AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly,
                                                   false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk() && tracker.RecordUse(sample).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> copyBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, copyBarriers.Size() == 1 &&
                                   copyBarriers[0].oldLayout == ResourceLayout::CopyDst &&
                                   copyBarriers[0].newLayout == ResourceLayout::ShaderReadOnly &&
                                   copyBarriers[0].srcStageMask == PipelineStage::Transfer &&
                                   copyBarriers[0].srcAccessMask == AccessFlags::TransferWrite &&
                                   copyBarriers[0].dstStageMask == PipelineStage::AllCommands &&
                                   copyBarriers[0].dstAccessMask == AccessFlags::MemoryRead);
        tracker.CommitSubmission();

        // ColorAttachment external write must seed ColorAttachmentOutput/ColorAttachmentWrite.
        NOVA_CHECK(context,
                   tracker.MarkExternalTextureRegionWritten(tex, 0, 0, TextureAspect::Color, Origin3D{0, 0, 0},
                                                            Extent3D{16, 16, 1}, ResourceLayout::ColorAttachment, true)
                           .IsOk());
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk() && tracker.RecordUse(sample).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> colorBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, colorBarriers.Size() == 1 &&
                                   colorBarriers[0].oldLayout == ResourceLayout::ColorAttachment &&
                                   colorBarriers[0].newLayout == ResourceLayout::ShaderReadOnly &&
                                   colorBarriers[0].srcStageMask == PipelineStage::ColorAttachmentOutput &&
                                   colorBarriers[0].srcAccessMask == AccessFlags::ColorAttachmentWrite &&
                                   colorBarriers[0].dstStageMask == PipelineStage::AllCommands &&
                                   colorBarriers[0].dstAccessMask == AccessFlags::MemoryRead);
        tracker.CommitSubmission();

        // DepthStencilAttachment external write must seed DepthStencilAttachment/DepthStencilWrite.
        NOVA_CHECK(context,
                   tracker.MarkExternalTextureRegionWritten(depthTex, 0, 0, TextureAspect::Depth, Origin3D{0, 0, 0},
                                                            Extent3D{16, 16, 1},
                                                            ResourceLayout::DepthStencilAttachment, true)
                           .IsOk());
        const ResourceUse depthSample = MakeTextureUse(depthTex.value, 0, 1, 0, 1, TextureAspect::Depth,
                                                       PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                       ResourceLayout::DepthStencilReadOnly, false, true, false, false,
                                                       false);
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(depthSample).IsOk() &&
                                   tracker.EndScope().IsOk());
        const Span<const Barrier> depthBarriers = tracker.LastScopeBarriers();
        NOVA_CHECK(context, depthBarriers.Size() == 1 &&
                                   depthBarriers[0].oldLayout == ResourceLayout::DepthStencilAttachment &&
                                   depthBarriers[0].newLayout == ResourceLayout::DepthStencilReadOnly &&
                                   depthBarriers[0].srcStageMask == PipelineStage::DepthStencilAttachment &&
                                   depthBarriers[0].srcAccessMask == AccessFlags::DepthStencilWrite &&
                                   depthBarriers[0].dstStageMask == PipelineStage::AllCommands &&
                                   depthBarriers[0].dstAccessMask == AccessFlags::MemoryRead);
        tracker.CommitSubmission();

        // ShaderReadOnly external write leaves read-ready state with no spurious self-barrier.
        NOVA_CHECK(context,
                   tracker.MarkExternalTextureRegionWritten(tex, 1, 0, TextureAspect::Color, Origin3D{0, 0, 0},
                                                            Extent3D{8, 8, 1}, ResourceLayout::ShaderReadOnly, true)
                           .IsOk());
        const ResourceUse sampleMip1 = TextureColorUse(tex.value, 1, 0, PipelineStage::FragmentShader,
                                                       AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly,
                                                       false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(sampleMip1).IsOk() &&
                                   tracker.EndScope().IsOk());
        NOVA_CHECK(context, tracker.LastScopeBarriers().IsEmpty());
        tracker.CommitSubmission();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunSyncTests(TestContext& context) {
    RunCase(context, "SYNC-01 subresource/range tracking and illegal overlap rejection",
            Sync01SubresourceTrackingAndOverlap);
    RunCase(context, "SYNC-02 minimal transition derivation (RAR no-op, RAW/WAR/WAW barriers)",
            Sync02TransitionsAndMinimalBarriers);
    RunCase(context, "SYNC-03 stage/access masks, visibility and undeclared diagnostics",
            Sync03MasksVisibilityAndDiagnostics);
    RunCase(context, "SYNC-04 compatible barrier merging and conflict preservation", Sync04MergeBarriers);
    RunCase(context, "SYNC-05 candidate state commit/abort and retry equivalence",
            Sync05CandidateStateCommitAbort);
    RunCase(context, "SYNC-06 MarkExternalTextureRegionWritten frontier stage/access propagation",
            Sync06ExternalTextureWriteFrontier);
}

} // namespace nova::rhi::test
