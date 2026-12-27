// One allocator, upload arena and descriptor pair per fence-gated submission slot.
Result<void> D3D12Device::Impl::Begin(Frame& f, u64 bytes) {
    if (closing || owner.m_shutdown != ShutdownFence::Idle) {
        return Fail("queue is draining");
    }
    auto r = Wait(f.fence);
    if (r.IsErr())
        return r;
    if (bytes > f.capacity) {
        Drop(f.staging);
        f.capacity = 0;
        const auto d = BufferResource(Align(bytes, kGranule));
        D3D12_HEAP_PROPERTIES props{};
        props.Type = D3D12_HEAP_TYPE_UPLOAD;
        HRESULT hr = dev->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                  nullptr, IID_PPV_ARGS(&f.staging));
        D3D12_RANGE empty{};
        if (SUCCEEDED(hr))
            hr = f.staging->Map(0, &empty, reinterpret_cast<void**>(&f.mapped));
        if (FAILED(hr))
            return Status(hr, "upload arena");
        f.capacity = d.Width;
    }
    f.cursor = f.views.next = f.samplers.next = 0;
    HRESULT hr = f.allocator->Reset();
    if (SUCCEEDED(hr))
        hr = f.list->Reset(f.allocator, nullptr);
    if (FAILED(hr))
        return Status(hr, "command reset");
    ID3D12DescriptorHeap* heaps[]{f.views.heap, f.samplers.heap};
    f.list->SetDescriptorHeaps(2, heaps);
    return Ok();
}
Result<void> D3D12Device::Impl::CheckStream(const CommandBuffer& commands) {
    auto reader = commands.Reader();
    CommandRecordView rec{};
    u32 views = 0;
    u32 samplers = 0;
    while (reader.Next(rec)) {
        if (rec.op == CommandOp::SetBindGroup) {
            auto* b = rec.TryAs<CommandSetBindGroupPayload>();
            if (!b || b->dynamicOffsetCount || b->group >= 4)
                return Fail("unsupported dynamic offset or group", ErrorCode::InvalidArgument, reader.Index());
            ErrorCode code{};
            auto* group = owner.m_bindGroups.Find(b->bindGroup, code);
            if (!group)
                return Fail("stale bind group", code, reader.Index());
            for (size_t i = 0; i < group->entries.Size(); ++i) {
                const auto& r = group->entries.Data()[i].resource;
                if (r.kind == BindGroupResource::Kind::Sampler)
                    ++samplers;
                else
                    ++views;
                if (views > kResources || samplers > kSamplers)
                    return Fail("descriptor budget", ErrorCode::OutOfCapacity, reader.Index());
                if (r.kind == BindGroupResource::Kind::TextureView) {
                    auto* n = View(TextureViewHandle(r.handle));
                    if (!n || !n->resource || n->backbuffer)
                        return Fail("invalid sampled texture");
                }
            }
        } else if (rec.op == CommandOp::BeginRenderPass) {
            auto* pass = rec.TryAs<CommandBeginRenderPassPayload>();
            if (!pass || pass->colorCount > 4)
                return Fail("invalid attachment count");
            for (u32 i = 0; i < pass->colorCount; ++i) {
                const auto& color = pass->colorAttachments[i];
                auto* n = View(color.view);
                if (!n || !n->resource || color.resolveTarget || (n->backbuffer && acquired.view != color.view))
                    return Fail("invalid attachment or missing acquire", ErrorCode::InvalidState, reader.Index());
            }
        }
    }
    if (reader.Index() != commands.CommandCount())
        return Fail("truncated stream");
    return Ok();
}
Result<void> D3D12Device::OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept {
    for (size_t i = 0; i < request.segments.Size(); ++i) {
        const auto* commands = request.segments[i].commandBuffer;
        if (!commands)
            return Fail("missing segment");
        auto r = m_impl->CheckStream(*commands);
        if (r.IsErr())
            return r;
    }
    return Ok();
}
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include "d3d12_timestamps.inc"
#endif

Result<SubmissionToken> D3D12Device::Submit(const CommandBuffer& commands) {
    Poll();
    SubmissionToken token{};
    auto r = PrepareSubmission(commands, token);
    if (r.IsErr())
        return Result<SubmissionToken>::Failure(r.GetError());
    auto& p = *m_impl;
    r = p.CheckStream(commands);
    if (r.IsErr())
        return Result<SubmissionToken>::Failure(r.GetError());
    auto& f = p.frames[p.serial % kFrames];
    u64 bytes = 0;
    // The usage table includes transitive uniform bindings. A buffer can
    // occur in many draws, but its latest CPU contents are uploaded once.
    const auto refs = commands.UsageSummary();
    for (auto& n : p.objects) {
        if (!n.resource)
            continue;
        n.pendingUpload = n.copied = false;
        n.candidateWrite = n.gpuWritten;
        n.candidate = n.state;
    }
    for (size_t i = 0; i < refs.Size(); ++i) {
        if (refs[i].kind != ResourceKind::Buffer)
            continue;
        auto* n = p.Find(ResourceKind::Buffer, refs[i].handle);
        if (!n)
            return Fail<SubmissionToken>("missing buffer");
        if (n->modified && !n->pendingUpload) {
            bytes += Align(n->modified, 512);
            n->pendingUpload = true;
        }
    }
    auto reader = commands.Reader();
    CommandRecordView rec{};
    while (reader.Next(rec)) {
        if (rec.op != CommandOp::CopyBufferToTexture)
            continue;
        const auto* a = rec.TryAs<CommandCopyBufferToTexturePayload>();
        if (!a || a->extent.width > 16384 || a->extent.height > 16384)
            return Fail<SubmissionToken>("copy range");
        if (a->bufferOffset % 512 || !a->bytesPerRow || a->bytesPerRow % 256) {
            bytes += Align(Align(u64(a->extent.width) * 8, 256) * a->extent.height, 512);
        }
    }
    if (bytes > UINT32_MAX)
        return Fail<SubmissionToken>("upload arena limit", ErrorCode::OutOfCapacity);
    r = p.Begin(f, bytes);
    if (r.IsErr())
        return Result<SubmissionToken>::Failure(r.GetError());
    for (size_t i = 0; i < refs.Size(); ++i) {
        if (refs[i].kind != ResourceKind::Buffer)
            continue;
        auto& n = *p.Find(ResourceKind::Buffer, refs[i].handle);
        if (!n.pendingUpload || n.copied)
            continue;
        n.copied = true;
        memcpy(f.mapped + f.cursor, n.shadow, n.modified);
        p.Transition(f, n, D3D12_RESOURCE_STATE_COPY_DEST);
        f.list->CopyBufferRegion(n.resource, 0, f.staging, f.cursor, n.modified);
        f.cursor += Align(n.modified, 512);
    }
    bool output = false;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (!p.timestampAttempted) {
        p.timestampAttempted = true;
        (void)EnsureTimestamps(p.dev, p.queue, p.timestampHeap, p.timestampReadback, p.timestampFrequency);
    }
    const u32 timestampSlot = static_cast<u32>(&f - p.frames);
    if (p.timestampHeap) {
        f.list->EndQuery(p.timestampHeap, D3D12_QUERY_TYPE_TIMESTAMP, 2u * timestampSlot);
    }
#endif
    r = p.Record(f, commands, output);
    if (r.IsErr()) {
        (void)f.list->Close();
        return Result<SubmissionToken>::Failure(r.GetError());
    }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (p.timestampHeap) {
        f.list->EndQuery(p.timestampHeap, D3D12_QUERY_TYPE_TIMESTAMP, 2u * timestampSlot + 1u);
        f.list->ResolveQueryData(p.timestampHeap, D3D12_QUERY_TYPE_TIMESTAMP, 2u * timestampSlot, 2u,
                                 p.timestampReadback, timestampSlot * kTimestampPairBytes);
    }
#endif
    r = p.Send(f, token.value);
    if (r.IsErr()) {
        if (IsLost())
            MarkPartialExecutionFailure(commands, commands.CommandCount());
        return Result<SubmissionToken>::Failure(r.GetError());
    }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (p.timestampHeap) {
        f.timedToken = token;
    }
#endif
    for (auto& n : p.objects) {
        if (!n.resource)
            continue;
        if (n.copied)
            n.modified = 0;
        n.gpuWritten = n.candidateWrite;
        // D3D12 buffers decay to COMMON on completion of ExecuteCommandLists.
        n.state = n.kind == ResourceKind::Buffer ? D3D12_RESOURCE_STATE_COMMON : n.candidate;
    }
    if (output)
        p.presentValue = token.value;
    return Result<SubmissionToken>::Success(PublishSubmission(commands, token));
}
Result<void> D3D12Device::Readback(TextureHandle h, Span<u8> rgba) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto desc = GetTextureDesc(h);
    if (desc.IsErr())
        return Result<void>::Failure(desc.GetError());
    const auto& d = desc.Value();
    const u64 row = u64(d.extent.width) * 4;
    if ((d.format != Format::RGBA8Unorm && d.format != Format::BGRA8Unorm) ||
        !HasUsage(d.usage, TextureUsage::CopySrc) || !rgba.Data() || rgba.Size() < row * d.extent.height)
        return Fail("readback requires RGBA8 or BGRA8");
    auto& p = *m_impl;
    auto* n = p.Find(ResourceKind::Texture, h.value);
    if (!n || !n->resource || (n->backbuffer && h != p.acquired.texture))
        return Fail("invalid readback source");
    auto& f = p.frames[p.serial % kFrames];
    const u64 pitch = Align(row, 256);
    auto buf = BufferResource(pitch * d.extent.height);
    D3D12_HEAP_PROPERTIES props{};
    props.Type = D3D12_HEAP_TYPE_READBACK;
    ID3D12Resource* staging = nullptr;
    auto hr = p.dev->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_COPY_DEST,
                                             nullptr, IID_PPV_ARGS(&staging));
    if (FAILED(hr))
        return p.Status(hr, "readback buffer");
    auto r = p.Begin(f, 0);
    if (r.IsOk()) {
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = n->resource;
        to.pResource = staging;
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Footprint = {NativeFormat(d.format), d.extent.width, d.extent.height, 1,
                                        static_cast<u32>(pitch)};
        n->candidate = n->state;
        p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_SOURCE);
        f.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        p.Transition(f, *n, n->state);
        r = p.SendReadback(f, staging);
    }
    if (r.IsOk()) {
        void* data = nullptr;
        r = p.Status(staging->Map(0, nullptr, &data), "Map readback");
        if (r.IsOk()) {
            for (u32 y = 0; y < d.extent.height; ++y) {
                auto* dst = rgba.Data() + y * row;
                memcpy(dst, static_cast<u8*>(data) + y * pitch, row);
                if (d.format == Format::BGRA8Unorm)
                    for (u32 x = 0; x < row; x += 4) {
                        auto b = dst[x];
                        dst[x] = dst[x + 2];
                        dst[x + 2] = b;
                    }
            }
            D3D12_RANGE empty{};
            staging->Unmap(0, &empty);
        }
    }
    Drop(staging);
    return r;
}
Result<void> D3D12Device::Impl::Send(Frame& f, u64 token) {
    HRESULT hr = f.list->Close();
    if (FAILED(hr))
        return Status(hr, "command close");
    if (serial >= kLastWorkSerial || closing || owner.m_shutdown != ShutdownFence::Idle) {
        return Fail("queue unavailable for submission", ErrorCode::OutOfCapacity);
    }
    ID3D12CommandList* lists[]{f.list};
    queue->ExecuteCommandLists(1, lists);
    hr = queue->Signal(fence, ++serial);
    if (FAILED(hr)) {
        owner.MarkDeviceLost(ErrorCode::DeviceLost);
        return Status(hr, "queue signal");
    }
    f.fence = serial;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Other direct work (readback, Compute) also recycles these slots.
    f.timedToken = {};
#endif
    if (token)
        signals[&f - frames] = {serial, token};
    return Ok();
}
Result<void> D3D12Device::Impl::SendReadback(Frame& frame, ID3D12Resource*& destination) {
    const u64 before = serial;
    auto result = Send(frame, 0);
    if (result.IsOk()) {
        result = Wait(frame.fence);
    }
    if (result.IsErr() && serial != before) {
        // ExecuteCommandLists has run, even if its queue signal failed.
        // The CPU error proves nothing about the lifetime of the copy.
        // Quarantine this device, including on a failed event registration.
        // No new readback can start after MarkDeviceLost. The owner drains
        // the queue or confirms removal before releasing the device.
        heldReadback = destination;
        destination = nullptr;
        if (!owner.IsLost()) {
            owner.MarkDeviceLost(ErrorCode::DeviceLost);
        }
    }
    return result;
}
void D3D12Device::Impl::Transition(Frame& f, Native& n, D3D12_RESOURCE_STATES next) {
    if (n.candidate == next)
        return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {n.resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, n.candidate, next};
    f.list->ResourceBarrier(1, &barrier);
    n.candidate = next;
}
namespace {
D3D12_RESOURCE_STATES Destination(const Barrier& barrier) {
    if (barrier.kind == ResourceKind::Buffer) {
        if (AnyAccess(barrier.dstAccessMask & AccessFlags::TransferWrite))
            return D3D12_RESOURCE_STATE_COPY_DEST;
        if (AnyAccess(barrier.dstAccessMask & AccessFlags::TransferRead))
            return D3D12_RESOURCE_STATE_COPY_SOURCE;
        if (AnyAccess(barrier.dstAccessMask & AccessFlags::IndexBufferRead))
            return D3D12_RESOURCE_STATE_INDEX_BUFFER;
        return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
    }
    switch (barrier.newLayout) {
        case ResourceLayout::ColorAttachment:
            return D3D12_RESOURCE_STATE_RENDER_TARGET;
        case ResourceLayout::DepthStencilAttachment:
            return D3D12_RESOURCE_STATE_DEPTH_WRITE;
        case ResourceLayout::DepthStencilReadOnly:
            return D3D12_RESOURCE_STATE_DEPTH_READ;
        case ResourceLayout::ShaderReadOnly:
            return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        case ResourceLayout::CopyDst:
            return D3D12_RESOURCE_STATE_COPY_DEST;
        case ResourceLayout::CopySrc:
            return D3D12_RESOURCE_STATE_COPY_SOURCE;
        default:
            return D3D12_RESOURCE_STATE_COMMON;
    }
}
} // namespace
Result<void> D3D12Device::Impl::Record(Frame& f, const CommandBuffer& commands, bool& output) {
    auto* cmd = f.list;
    auto reader = commands.Reader();
    CommandRecordView rec{};
    const auto barriers = commands.Barriers();
    u32 barrierCursor = 0;
    const RenderPipelineInfo* pipeline = nullptr;
    Native* root = nullptr;
    Native* targets[4]{};
    const CommandBeginRenderPassPayload* pass = nullptr;
    while (reader.Next(rec)) {
        auto bad = [&]() { return Fail("invalid DX12 stream", ErrorCode::InvalidArgument, reader.Index()); };
        switch (rec.op) {
            case CommandOp::Barriers: {
                auto* a = rec.TryAs<CommandBarriersPayload>();
                if (!a || pass || a->first != barrierCursor || !a->count || u64(a->first) + a->count > barriers.Size())
                    return bad();
                for (u32 i = 0; i < a->count; ++i) {
                    const auto& b = barriers[barrierCursor++];
                    auto* n = Find(b.kind, b.handle);
                    if (!n || !n->resource || (n->backbuffer && b.handle != acquired.texture.value))
                        return bad();
                    Transition(f, *n, Destination(b));
                }
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                auto* a = rec.TryAs<CommandCopyBufferToBufferPayload>();
                if (!a || pass || a->source == a->destination || !a->size)
                    return bad();
                auto* src = Find(ResourceKind::Buffer, a->source.value);
                auto* dst = Find(ResourceKind::Buffer, a->destination.value);
                if (!src || !dst || a->sourceOffset > src->logicalBytes ||
                    a->size > src->logicalBytes - a->sourceOffset || a->destinationOffset > dst->logicalBytes ||
                    a->size > dst->logicalBytes - a->destinationOffset)
                    return bad();
                Transition(f, *src, D3D12_RESOURCE_STATE_COPY_SOURCE);
                Transition(f, *dst, D3D12_RESOURCE_STATE_COPY_DEST);
                cmd->CopyBufferRegion(dst->resource, a->destinationOffset, src->resource, a->sourceOffset, a->size);
                dst->candidateWrite = true;
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                auto* a = rec.TryAs<CommandCopyBufferToTexturePayload>();
                if (!a || pass || a->mipLevel || a->arrayLayer || !a->extent.width || !a->extent.height ||
                    a->extent.depth != 1 || a->origin.z)
                    return bad();
                auto* src = Find(ResourceKind::Buffer, a->buffer.value);
                auto* dst = Find(ResourceKind::Texture, a->texture.value);
                if (!src || !dst || dst->backbuffer)
                    return bad();
                auto desc = dst->resource->GetDesc();
                if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) || a->origin.x > desc.Width ||
                    a->extent.width > desc.Width - a->origin.x || a->origin.y > desc.Height ||
                    a->extent.height > desc.Height - a->origin.y)
                    return bad();
                desc.Width = a->extent.width;
                desc.Height = a->extent.height;
                D3D12_TEXTURE_COPY_LOCATION to{}, from{};
                to.pResource = dst->resource;
                from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                u64 rowBytes = 0;
                dev->GetCopyableFootprints(&desc, 0, 1, 0, &from.PlacedFootprint, nullptr, &rowBytes, nullptr);
                const u64 stride = a->bytesPerRow ? a->bytesPerRow : rowBytes;
                if (stride < rowBytes || !desc.Height || rowBytes > UINT32_MAX || a->bufferOffset > src->logicalBytes)
                    return bad();
                const u64 remaining = src->logicalBytes - a->bufferOffset;
                if (rowBytes > remaining || (desc.Height > 1u && stride > (remaining - rowBytes) / (desc.Height - 1u)))
                    return bad();
                if (!(a->bufferOffset % 512) && !(stride % 256)) {
                    Transition(f, *src, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    from.pResource = src->resource;
                    from.PlacedFootprint.Offset = a->bufferOffset;
                    from.PlacedFootprint.Footprint.RowPitch = static_cast<u32>(stride);
                } else {
                    if (src->candidateWrite)
                        return Fail("GPU-generated texture copy requires aligned footprint");
                    const auto pitch = from.PlacedFootprint.Footprint.RowPitch;
                    f.cursor = Align(f.cursor, 512);
                    if (f.cursor + u64(pitch) * desc.Height > f.capacity)
                        return bad();
                    from.pResource = f.staging;
                    from.PlacedFootprint.Offset = f.cursor;
                    for (u32 i = 0; i < desc.Height; ++i) {
                        memcpy(f.mapped + f.cursor, src->shadow + a->bufferOffset + i * stride, rowBytes);
                        f.cursor += pitch;
                    }
                }
                Transition(f, *dst, D3D12_RESOURCE_STATE_COPY_DEST);
                cmd->CopyTextureRegion(&to, a->origin.x, a->origin.y, 0, &from, nullptr);
                break;
            }
            case CommandOp::BeginRenderPass: {
                auto* a = rec.TryAs<CommandBeginRenderPassPayload>();
                if (pass || !a || a->colorCount > 4)
                    return bad();
                pass = a;
                D3D12_CPU_DESCRIPTOR_HANDLE handles[4]{};
                D3D12_CPU_DESCRIPTOR_HANDLE depth{};
                D3D12_RESOURCE_DESC size{};
                for (u32 i = 0; i < a->colorCount; ++i) {
                    auto& c = a->colorAttachments[i];
                    auto* n = View(c.view);
                    if (!n || !n->resource || c.resolveTarget || (n->backbuffer && acquired.view != c.view))
                        return bad();
                    targets[i] = n;
                    if (n->backbuffer)
                        output = true;
                    size = n->resource->GetDesc();
                    handles[i] = rtv.Cpu(static_cast<u32>(n - objects));
                    Transition(f, *n, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    if (c.loadOp == LoadOp::Clear)
                        f.ClearTarget(*n, handles[i], &c.clearValue.r);
                }
                if (a->hasDepth) {
                    auto& d = a->depthAttachment;
                    auto* n = View(d.view);
                    if (!n || !n->resource)
                        return bad();
                    size = n->resource->GetDesc();
                    depth = dsv.Cpu(static_cast<u32>(n - objects));
                    Transition(f, *n, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                    D3D12_CLEAR_FLAGS flags{};
                    if (d.depthLoadOp == LoadOp::Clear)
                        flags |= D3D12_CLEAR_FLAG_DEPTH;
                    if (size.Format == DXGI_FORMAT_D24_UNORM_S8_UINT && d.stencilLoadOp == LoadOp::Clear)
                        flags |= D3D12_CLEAR_FLAG_STENCIL;
                    if (flags)
                        cmd->ClearDepthStencilView(depth, flags, d.depthClearValue, d.stencilClearValue, 0, nullptr);
                }
                cmd->OMSetRenderTargets(a->colorCount, handles, FALSE, a->hasDepth ? &depth : nullptr);
                D3D12_VIEWPORT port{0, 0, static_cast<float>(size.Width), static_cast<float>(size.Height), 0, 1};
                D3D12_RECT rect{0, 0, static_cast<LONG>(size.Width), static_cast<LONG>(size.Height)};
                cmd->RSSetViewports(1, &port);
                cmd->RSSetScissorRects(1, &rect);
                break;
            }
            case CommandOp::EndRenderPass: {
                if (!pass)
                    return bad();
                for (u32 i = 0; i < pass->colorCount; ++i) {
                    if (pass->colorAttachments[i].storeOp == StoreOp::Discard)
                        cmd->DiscardResource(targets[i]->resource, nullptr);
                }
                pass = nullptr;
                pipeline = nullptr;
                root = nullptr;
                break;
            }
            case CommandOp::SetPipeline: {
                auto* a = rec.TryAs<CommandSetPipelinePayload>();
                if (!pass || !a)
                    return bad();
                auto val = owner.GetRenderPipelineInfo(a->pipeline);
                auto* n = Find(ResourceKind::RenderPipeline, a->pipeline.value);
                if (val.IsErr() || !n)
                    return bad();
                pipeline = val.Value();
                auto* layout = Find(ResourceKind::PipelineLayout, pipeline->layout.value);
                if (!layout)
                    return bad();
                if (root != layout)
                    cmd->SetGraphicsRootSignature(layout->root);
                root = layout;
                cmd->SetPipelineState(n->pso);
                cmd->OMSetStencilRef(pipeline->depthStencil.stencilReference);
                constexpr D3D12_PRIMITIVE_TOPOLOGY modes[]{
                    D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
                    D3D_PRIMITIVE_TOPOLOGY_LINELIST, D3D_PRIMITIVE_TOPOLOGY_POINTLIST};
                cmd->IASetPrimitiveTopology(modes[static_cast<u32>(pipeline->primitive.topology)]);
                break;
            }
            case CommandOp::SetBindGroup: {
                auto* a = rec.TryAs<CommandSetBindGroupPayload>();
                if (!root || !a)
                    return bad();
                auto r = Bind(f, *root, *a);
                if (r.IsErr())
                    return r;
                break;
            }
            case CommandOp::SetVertexBuffer: {
                auto* a = rec.TryAs<CommandSetVertexBufferPayload>();
                if (!pipeline || !a)
                    return bad();
                auto* n = Find(ResourceKind::Buffer, a->buffer.value);
                if (!n || a->offset >= n->logicalBytes || (n->logicalBytes - a->offset) > UINT32_MAX)
                    return bad();
                u32 stride = 0;
                for (size_t i = 0; i < pipeline->vertexBuffers.Size(); ++i) {
                    const auto& vb = pipeline->vertexBuffers.Data()[i];
                    if (vb.slot == a->slot)
                        stride = static_cast<u32>(vb.stride);
                }
                if (!stride)
                    return bad();
                Transition(f, *n, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
                D3D12_VERTEX_BUFFER_VIEW view{n->resource->GetGPUVirtualAddress() + a->offset,
                                              static_cast<u32>(n->logicalBytes - a->offset), stride};
                cmd->IASetVertexBuffers(a->slot, 1, &view);
                break;
            }
            case CommandOp::SetIndexBuffer: {
                auto* a = rec.TryAs<CommandSetIndexBufferPayload>();
                if (!pass || !a)
                    return bad();
                auto* n = Find(ResourceKind::Buffer, a->buffer.value);
                if (!n || a->offset >= n->logicalBytes || (n->logicalBytes - a->offset) > UINT32_MAX)
                    return bad();
                Transition(f, *n, D3D12_RESOURCE_STATE_INDEX_BUFFER);
                D3D12_INDEX_BUFFER_VIEW view{
                    n->resource->GetGPUVirtualAddress() + a->offset, static_cast<u32>(n->logicalBytes - a->offset),
                    a->format == IndexFormat::Uint16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
                cmd->IASetIndexBuffer(&view);
                break;
            }
            case CommandOp::SetViewport: {
                auto* a = rec.TryAs<CommandSetViewportPayload>();
                if (!pass || !a)
                    return bad();
                const auto& v = a->viewport;
                D3D12_VIEWPORT view{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
                cmd->RSSetViewports(1, &view);
                break;
            }
            case CommandOp::SetScissor: {
                auto* a = rec.TryAs<CommandSetScissorPayload>();
                if (!pass || !a)
                    return bad();
                auto s = a->scissor;
                D3D12_RECT rect{static_cast<LONG>(s.x), static_cast<LONG>(s.y), static_cast<LONG>(s.x + s.width),
                                static_cast<LONG>(s.y + s.height)};
                cmd->RSSetScissorRects(1, &rect);
                break;
            }
            case CommandOp::Draw: {
                auto* a = rec.TryAs<CommandDrawPayload>();
                if (!pipeline || !a)
                    return bad();
                cmd->DrawInstanced(a->vertexCount, a->instanceCount, a->firstVertex, a->firstInstance);
                break;
            }
            case CommandOp::DrawIndexed: {
                auto* a = rec.TryAs<CommandDrawIndexedPayload>();
                if (!pipeline || !a)
                    return bad();
                cmd->DrawIndexedInstanced(a->indexCount, a->instanceCount, a->firstIndex, a->baseVertex,
                                          a->firstInstance);
                break;
            }
            default:
                return bad();
        }
    }
    if (pass || reader.Index() != commands.CommandCount() || barrierCursor != barriers.Size())
        return Fail("incomplete stream");
    if (output)
        Transition(f, *View(acquired.view), D3D12_RESOURCE_STATE_PRESENT);
    return Ok();
}
