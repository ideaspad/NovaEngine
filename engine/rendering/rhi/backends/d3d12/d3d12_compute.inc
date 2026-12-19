// Private D3D12 hardware Compute & single ExecuteIndirect implementation.
// Included only by d3d12_device.cpp. Zero STL containers (ADR-0012).
namespace {

[[nodiscard]] bool CheckComputeRangeU64(u64 cap, u64 off, u64 len) noexcept {
    return off <= cap && len <= cap - off;
}

[[nodiscard]] Result<void> ValidateComputeBinding(const D3D12ComputeBinding& b, const Native& n) noexcept {
    const u64 logicalCap = n.logicalBytes ? n.logicalBytes : n.bytes;
    if (b.byteOffset > logicalCap)
        return Fail("compute binding offset out of bounds", ErrorCode::OutOfCapacity);
    const u64 resolvedSize = b.byteSize == 0u ? (logicalCap - b.byteOffset) : b.byteSize;
    if (!CheckComputeRangeU64(logicalCap, b.byteOffset, resolvedSize) || resolvedSize == 0u)
        return Fail("compute binding range out of bounds", ErrorCode::OutOfCapacity);

    switch (b.kind) {
        case D3D12ComputeBinding::Kind::Cbv: {
            if ((b.byteOffset % 256u) != 0u)
                return Fail("CBV offset must be 256-byte aligned", ErrorCode::InvalidAlignment);
            const u64 aligned = Align(resolvedSize, 256u);
            if (aligned > 65536u || !CheckComputeRangeU64(n.bytes, b.byteOffset, aligned))
                return Fail("CBV size out of bounds", ErrorCode::OutOfCapacity);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::RawSrv:
        case D3D12ComputeBinding::Kind::RawUav: {
            if ((b.byteOffset % 4u) != 0u || (resolvedSize % 4u) != 0u)
                return Fail("Raw view offset/size must be 4-byte aligned", ErrorCode::InvalidAlignment);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::StructuredSrv:
        case D3D12ComputeBinding::Kind::StructuredUav: {
            if (b.structureByteStride == 0u || (b.byteOffset % b.structureByteStride) != 0u ||
                (resolvedSize % b.structureByteStride) != 0u)
                return Fail("Structured view stride/offset/size invalid", ErrorCode::InvalidAlignment);
            return Ok();
        }
    }
    return Fail("unknown compute binding kind", ErrorCode::InvalidArgument);
}

[[nodiscard]] Result<void> CreateComputeView(ID3D12Device* dev, const D3D12ComputeBinding& b, const Native& n,
                                             D3D12_CPU_DESCRIPTOR_HANDLE cpu) noexcept {
    auto valid = ValidateComputeBinding(b, n);
    if (valid.IsErr())
        return valid;
    const u64 logicalCap = n.logicalBytes ? n.logicalBytes : n.bytes;
    const u64 resolvedSize = b.byteSize == 0u ? (logicalCap - b.byteOffset) : b.byteSize;

    switch (b.kind) {
        case D3D12ComputeBinding::Kind::Cbv: {
            const u64 aligned = Align(resolvedSize, 256u);
            D3D12_CONSTANT_BUFFER_VIEW_DESC d{};
            d.BufferLocation = n.resource->GetGPUVirtualAddress() + b.byteOffset;
            d.SizeInBytes = static_cast<UINT>(aligned);
            dev->CreateConstantBufferView(&d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::RawSrv: {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_R32_TYPELESS;
            d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Buffer.FirstElement = b.byteOffset / 4u;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / 4u);
            d.Buffer.StructureByteStride = 0u;
            d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            dev->CreateShaderResourceView(n.resource, &d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::RawUav: {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_R32_TYPELESS;
            d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            d.Buffer.FirstElement = b.byteOffset / 4u;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / 4u);
            d.Buffer.StructureByteStride = 0u;
            d.Buffer.CounterOffsetInBytes = 0u;
            d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            dev->CreateUnorderedAccessView(n.resource, nullptr, &d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::StructuredSrv: {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_UNKNOWN;
            d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Buffer.FirstElement = b.byteOffset / b.structureByteStride;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / b.structureByteStride);
            d.Buffer.StructureByteStride = b.structureByteStride;
            d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
            dev->CreateShaderResourceView(n.resource, &d, cpu);
            return Ok();
        }
        case D3D12ComputeBinding::Kind::StructuredUav: {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_UNKNOWN;
            d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            d.Buffer.FirstElement = b.byteOffset / b.structureByteStride;
            d.Buffer.NumElements = static_cast<UINT>(resolvedSize / b.structureByteStride);
            d.Buffer.StructureByteStride = b.structureByteStride;
            d.Buffer.CounterOffsetInBytes = 0u;
            d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
            dev->CreateUnorderedAccessView(n.resource, nullptr, &d, cpu);
            return Ok();
        }
    }
    return Fail("unknown compute binding kind", ErrorCode::InvalidArgument);
}

[[nodiscard]] D3D12_DESCRIPTOR_RANGE_TYPE ComputeRangeType(D3D12ComputeBinding::Kind kind) noexcept {
    switch (kind) {
        case D3D12ComputeBinding::Kind::Cbv:
            return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
        case D3D12ComputeBinding::Kind::RawSrv:
        case D3D12ComputeBinding::Kind::StructuredSrv:
            return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        case D3D12ComputeBinding::Kind::RawUav:
        case D3D12ComputeBinding::Kind::StructuredUav:
            return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    }
    return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
}

[[nodiscard]] D3D12_RESOURCE_STATES ComputeTargetState(D3D12ComputeBinding::Kind kind) noexcept {
    switch (kind) {
        case D3D12ComputeBinding::Kind::Cbv:
            return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        case D3D12ComputeBinding::Kind::RawSrv:
        case D3D12ComputeBinding::Kind::StructuredSrv:
            return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        case D3D12ComputeBinding::Kind::RawUav:
        case D3D12ComputeBinding::Kind::StructuredUav:
            return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}

} // namespace

Result<void> D3D12Device::ExecuteComputePasses(Span<const D3D12ComputePassDesc> passes) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    if (passes.IsEmpty() || passes.Size() > 32u)
        return Fail("compute pass count must be 1..32", ErrorCode::InvalidArgument);

    auto& p = *m_impl;
    for (auto& obj : p.objects) {
        if (!obj.resource)
            continue;
        obj.pendingUpload = obj.copied = false;
        obj.candidateWrite = obj.gpuWritten;
        obj.candidate = obj.state;
    }

    // Phase 1: Preflight all passes, validate DXIL & buffer handles, compute upload arena bytes.
    u64 uploadBytes = 0;
    u32 totalDescriptors = 0;
    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        const auto& pass = passes[pi];
        const char* dxilReason = "compute pass requires valid DXIL bytecode";
        if (!ValidateDxilContainer(pass.dxilBytecode, ShaderStage::Compute, dxilReason))
            return Fail(dxilReason, ErrorCode::InvalidArgument, static_cast<u32>(pi));
        if (pass.groupCountX == 0u || pass.groupCountY == 0u || pass.groupCountZ == 0u ||
            pass.groupCountX > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
            pass.groupCountY > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
            pass.groupCountZ > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
            return Fail("compute dispatch group counts out of range", ErrorCode::InvalidArgument,
                        static_cast<u32>(pi));
        if (pass.bindings.Size() > kRootSlots)
            return Fail("compute binding count exceeds root slot budget", ErrorCode::OutOfCapacity,
                        static_cast<u32>(pi));
        totalDescriptors += static_cast<u32>(pass.bindings.Size());
        for (size_t bi = 0; bi < pass.bindings.Size(); ++bi) {
            const auto& b = pass.bindings[bi];
            auto bDesc = GetBufferDesc(b.buffer);
            if (bDesc.IsErr())
                return Result<void>::Failure(bDesc.GetError());
            const bool isUav = b.kind == D3D12ComputeBinding::Kind::RawUav ||
                               b.kind == D3D12ComputeBinding::Kind::StructuredUav;
            if (isUav && !HasUsage(bDesc.Value().usage, BufferUsage::Storage))
                return Fail("UAV binding requires BufferUsage::Storage", ErrorCode::InvalidState,
                            static_cast<u32>(bi));
            auto* n = p.Find(ResourceKind::Buffer, b.buffer.value);
            if (!n || !n->resource)
                return Fail("missing native D3D12 compute buffer", ErrorCode::InvalidHandle, static_cast<u32>(bi));
            auto bindingCheck = ValidateComputeBinding(b, *n);
            if (bindingCheck.IsErr())
                return bindingCheck;
            if (n->modified && !n->pendingUpload) {
                uploadBytes += Align(n->modified, 512u);
                n->pendingUpload = true;
            }
        }
    }
    if (totalDescriptors > kResources)
        return Fail("compute descriptor budget exceeded", ErrorCode::OutOfCapacity);

    // Phase 2: Build native compute root signatures & compute PSOs before resetting command list.
    ID3D12RootSignature* rootSigs[32]{};
    ID3D12PipelineState* psos[32]{};
    auto cleanupPipelines = [&]() {
        for (size_t i = 0; i < passes.Size(); ++i) {
            Drop(psos[i]);
            Drop(rootSigs[i]);
        }
    };

    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        const auto& pass = passes[pi];
        D3D12_ROOT_PARAMETER params[kRootSlots]{};
        D3D12_DESCRIPTOR_RANGE ranges[kRootSlots]{};
        for (size_t bi = 0; bi < pass.bindings.Size(); ++bi) {
            const auto& b = pass.bindings[bi];
            ranges[bi] = {ComputeRangeType(b.kind), 1u, b.shaderRegister, b.registerSpace, 0u};
            params[bi].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[bi].DescriptorTable = {1u, &ranges[bi]};
            params[bi].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        D3D12_ROOT_SIGNATURE_DESC rsDesc{static_cast<UINT>(pass.bindings.Size()), params, 0u, nullptr,
                                         D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob* blob = nullptr;
        ID3DBlob* errBlob = nullptr;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errBlob);
        Drop(errBlob);
        if (SUCCEEDED(hr))
            hr = p.dev->CreateRootSignature(0u, blob->GetBufferPointer(), blob->GetBufferSize(),
                                            IID_PPV_ARGS(&rootSigs[pi]));
        Drop(blob);
        if (FAILED(hr)) {
            cleanupPipelines();
            return p.Status(hr, "CreateRootSignature(Compute)");
        }

        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = rootSigs[pi];
        psoDesc.CS = {pass.dxilBytecode.Data(), pass.dxilBytecode.Size()};
        hr = p.dev->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&psos[pi]));
        if (FAILED(hr)) {
            cleanupPipelines();
            return p.Status(hr, "CreateComputePipelineState");
        }
    }

    // Phase 3: Record uploads, compute dispatches, and explicit D3D12 UAV barriers.
    auto& f = p.frames[p.serial % kFrames];
    auto r = p.Begin(f, uploadBytes);
    if (r.IsErr()) {
        cleanupPipelines();
        return r;
    }

    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        for (size_t bi = 0; bi < passes[pi].bindings.Size(); ++bi) {
            auto* n = p.Find(ResourceKind::Buffer, passes[pi].bindings[bi].buffer.value);
            if (!n || !n->pendingUpload || n->copied)
                continue;
            n->copied = true;
            memcpy(f.mapped + f.cursor, n->shadow, n->modified);
            p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_DEST);
            f.list->CopyBufferRegion(n->resource, 0u, f.staging, f.cursor, n->modified);
            f.cursor += Align(n->modified, 512u);
        }
    }

    for (size_t pi = 0; pi < passes.Size(); ++pi) {
        const auto& pass = passes[pi];
        f.list->SetPipelineState(psos[pi]);
        f.list->SetComputeRootSignature(rootSigs[pi]);

        D3D12_RESOURCE_BARRIER uavBarriers[kRootSlots]{};
        u32 uavBarrierCount = 0u;
        for (size_t bi = 0; bi < pass.bindings.Size(); ++bi) {
            const auto& b = pass.bindings[bi];
            auto* n = p.Find(ResourceKind::Buffer, b.buffer.value);
            p.Transition(f, *n, ComputeTargetState(b.kind));
            const u32 slot = f.views.next++;
            auto viewRes = CreateComputeView(p.dev, b, *n, f.views.Cpu(slot));
            if (viewRes.IsErr()) {
                (void)f.list->Close();
                cleanupPipelines();
                return viewRes;
            }
            f.list->SetComputeRootDescriptorTable(static_cast<UINT>(bi), f.views.Gpu(slot));
            const bool isUav = b.kind == D3D12ComputeBinding::Kind::RawUav ||
                               b.kind == D3D12ComputeBinding::Kind::StructuredUav;
            if (isUav) {
                n->candidateWrite = true;
                if (pass.emitUavBarriersAfter && uavBarrierCount < kRootSlots) {
                    uavBarriers[uavBarrierCount].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    uavBarriers[uavBarrierCount].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
                    uavBarriers[uavBarrierCount].UAV.pResource = n->resource;
                    ++uavBarrierCount;
                }
            }
        }

        f.list->Dispatch(pass.groupCountX, pass.groupCountY, pass.groupCountZ);
        if (uavBarrierCount > 0u) {
            f.list->ResourceBarrier(uavBarrierCount, uavBarriers);
        }
    }

    r = p.Send(f, 0u);
    if (r.IsOk())
        r = p.Wait(f.fence);

    cleanupPipelines();
    if (r.IsErr())
        return r;

    for (auto& n : p.objects) {
        if (!n.resource)
            continue;
        if (n.copied || n.candidateWrite)
            n.modified = 0u;
        n.gpuWritten = n.candidateWrite;
        // D3D12 buffers decay to COMMON upon ExecuteCommandLists completion.
        n.state = n.kind == ResourceKind::Buffer ? D3D12_RESOURCE_STATE_COMMON : n.candidate;
    }
    return Ok();
}

Result<void> D3D12Device::ReadbackBuffer(BufferHandle source, u64 offset, Span<u8> outBytes) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto bDesc = GetBufferDesc(source);
    if (bDesc.IsErr())
        return Result<void>::Failure(bDesc.GetError());
    if (!HasUsage(bDesc.Value().usage, BufferUsage::CopySrc))
        return Fail("ReadbackBuffer requires BufferUsage::CopySrc", ErrorCode::InvalidState);
    if (!outBytes.Data() || outBytes.Size() == 0u ||
        !CheckComputeRangeU64(bDesc.Value().size, offset, outBytes.Size()))
        return Fail("ReadbackBuffer range invalid or out of bounds", ErrorCode::OutOfCapacity);

    auto& p = *m_impl;
    auto* n = p.Find(ResourceKind::Buffer, source.value);
    if (!n || !n->resource)
        return Fail("missing native D3D12 readback source buffer", ErrorCode::InvalidHandle);

    D3D12_HEAP_PROPERTIES rbProps{};
    rbProps.Type = D3D12_HEAP_TYPE_READBACK;
    const D3D12_RESOURCE_DESC rbDesc = BufferResource(Align(outBytes.Size(), 256u));
    ID3D12Resource* rbResource = nullptr;
    HRESULT hr = p.dev->CreateCommittedResource(&rbProps, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rbResource));
    if (FAILED(hr))
        return p.Status(hr, "CreateCommittedResource(ReadbackBuffer)");

    auto& f = p.frames[p.serial % kFrames];
    const u64 uploadBytes = n->modified ? Align(n->modified, 512u) : 0u;
    auto r = p.Begin(f, uploadBytes);
    if (r.IsOk()) {
        n->candidate = n->state;
        if (n->modified) {
            memcpy(f.mapped + f.cursor, n->shadow, n->modified);
            p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_DEST);
            f.list->CopyBufferRegion(n->resource, 0u, f.staging, f.cursor, n->modified);
            f.cursor += Align(n->modified, 512u);
            n->modified = 0u;
        }
        p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_SOURCE);
        f.list->CopyBufferRegion(rbResource, 0u, n->resource, offset, outBytes.Size());
        r = p.Send(f, 0u);
    }
    if (r.IsOk())
        r = p.Wait(f.fence);
    if (r.IsOk()) {
        n->state = D3D12_RESOURCE_STATE_COMMON;
        void* mapped = nullptr;
        D3D12_RANGE readRange{0u, outBytes.Size()};
        r = p.Status(rbResource->Map(0u, &readRange, &mapped), "Map(ReadbackBuffer)");
        if (r.IsOk()) {
            memcpy(outBytes.Data(), mapped, outBytes.Size());
            D3D12_RANGE emptyWritten{0u, 0u};
            rbResource->Unmap(0u, &emptyWritten);
        }
    }
    Drop(rbResource);
    return r;
}

Result<void> D3D12Device::ExecuteSingleIndirectOrDirectDraw(const D3D12IndirectDrawDesc& desc) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return ready;
    auto& p = *m_impl;
    if (!desc.useDirectDrawInstead && !p.drawIndexedSignature)
        return Fail("D3D12 single ExecuteIndirect command signature unavailable", ErrorCode::UnsupportedPlatform);
    if (desc.targetWidth == 0u || desc.targetHeight == 0u)
        return Fail("invalid render target dimensions", ErrorCode::InvalidArgument);
    if (desc.graphicsBindings.Size() > kRootSlots || desc.graphicsBindings.Size() > kResources)
        return Fail("graphics binding count exceeds descriptor/root capacity", ErrorCode::OutOfCapacity);

    auto psoInfo = GetRenderPipelineInfo(desc.pipeline);
    if (psoInfo.IsErr())
        return Result<void>::Failure(psoInfo.GetError());
    auto* psoNative = p.Find(ResourceKind::RenderPipeline, desc.pipeline.value);
    auto* rootNative = p.Find(ResourceKind::PipelineLayout, psoInfo.Value()->layout.value);
    auto* rtNative = p.View(desc.colorTarget);
    auto* vbNative = p.Find(ResourceKind::Buffer, desc.vertexBuffer.value);
    auto* ibNative = p.Find(ResourceKind::Buffer, desc.indexBuffer.value);
    if (!psoNative || !psoNative->pso || !rootNative || !rootNative->root || !rtNative || !rtNative->resource ||
        !vbNative || !vbNative->resource || !ibNative || !ibNative->resource)
        return Fail("invalid pipeline, target, vertex, or index buffer", ErrorCode::InvalidHandle);

    Native* indNative = nullptr;
    if (!desc.useDirectDrawInstead) {
        auto indDesc = GetBufferDesc(desc.indirectBuffer);
        if (indDesc.IsErr())
            return Result<void>::Failure(indDesc.GetError());
        if (!HasUsage(indDesc.Value().usage, BufferUsage::Indirect))
            return Fail("indirect buffer lacks BufferUsage::Indirect", ErrorCode::InvalidState);
        if ((desc.indirectOffset % 4u) != 0u || !CheckComputeRangeU64(indDesc.Value().size, desc.indirectOffset, 20u))
            return Fail("indirect argument offset misaligned or out of range", ErrorCode::OutOfCapacity);
        indNative = p.Find(ResourceKind::Buffer, desc.indirectBuffer.value);
        if (!indNative || !indNative->resource)
            return Fail("missing native indirect buffer", ErrorCode::InvalidHandle);
    }

    for (auto& obj : p.objects) {
        if (!obj.resource)
            continue;
        obj.pendingUpload = obj.copied = false;
        obj.candidate = obj.state;
    }

    u64 uploadBytes = 0;
    auto markUpload = [&](Native* n) {
        if (n && n->modified && !n->pendingUpload) {
            uploadBytes += Align(n->modified, 512u);
            n->pendingUpload = true;
        }
    };
    markUpload(vbNative);
    markUpload(ibNative);
    markUpload(indNative);
    for (size_t i = 0; i < desc.graphicsBindings.Size(); ++i) {
        auto* n = p.Find(ResourceKind::Buffer, desc.graphicsBindings[i].buffer.value);
        if (!n || !n->resource)
            return Fail("missing graphics SRV/CBV buffer", ErrorCode::InvalidHandle);
        auto bindingCheck = ValidateComputeBinding(desc.graphicsBindings[i], *n);
        if (bindingCheck.IsErr())
            return bindingCheck;
        markUpload(n);
    }

    auto& f = p.frames[p.serial % kFrames];
    auto r = p.Begin(f, uploadBytes);
    if (r.IsErr())
        return r;

    auto flushUpload = [&](Native* n) {
        if (!n || !n->pendingUpload || n->copied)
            return;
        n->copied = true;
        memcpy(f.mapped + f.cursor, n->shadow, n->modified);
        p.Transition(f, *n, D3D12_RESOURCE_STATE_COPY_DEST);
        f.list->CopyBufferRegion(n->resource, 0u, f.staging, f.cursor, n->modified);
        f.cursor += Align(n->modified, 512u);
    };
    flushUpload(vbNative);
    flushUpload(ibNative);
    flushUpload(indNative);
    for (size_t i = 0; i < desc.graphicsBindings.Size(); ++i) {
        flushUpload(p.Find(ResourceKind::Buffer, desc.graphicsBindings[i].buffer.value));
    }

    p.Transition(f, *rtNative, D3D12_RESOURCE_STATE_RENDER_TARGET);
    p.Transition(f, *vbNative, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    p.Transition(f, *ibNative, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    if (indNative)
        p.Transition(f, *indNative, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);

    const auto rtSlot = static_cast<u32>(rtNative - p.objects);
    const auto rtvHandle = p.rtv.Cpu(rtSlot);
    const float clearColor[4]{0.0f, 0.0f, 0.0f, 1.0f};
    f.list->OMSetRenderTargets(1u, &rtvHandle, FALSE, nullptr);
    f.list->ClearRenderTargetView(rtvHandle, clearColor, 0u, nullptr);

    const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(desc.targetWidth), static_cast<float>(desc.targetHeight),
                            0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(desc.targetWidth), static_cast<LONG>(desc.targetHeight)};
    f.list->RSSetViewports(1u, &vp);
    f.list->RSSetScissorRects(1u, &scissor);
    f.list->SetPipelineState(psoNative->pso);
    f.list->SetGraphicsRootSignature(rootNative->root);
    f.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (size_t i = 0; i < desc.graphicsBindings.Size(); ++i) {
        const auto& gb = desc.graphicsBindings[i];
        auto* n = p.Find(ResourceKind::Buffer, gb.buffer.value);
        const D3D12_RESOURCE_STATES st =
                gb.kind == D3D12ComputeBinding::Kind::Cbv
                        ? D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
                        : (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        p.Transition(f, *n, st);
        const u32 slot = f.views.next++;
        auto vr = CreateComputeView(p.dev, gb, *n, f.views.Cpu(slot));
        if (vr.IsErr()) {
            (void)f.list->Close();
            return vr;
        }
        f.list->SetGraphicsRootDescriptorTable(static_cast<UINT>(i), f.views.Gpu(slot));
    }

    const D3D12_VERTEX_BUFFER_VIEW vbv{vbNative->resource->GetGPUVirtualAddress(), static_cast<UINT>(vbNative->bytes),
                                       desc.vertexStride};
    const D3D12_INDEX_BUFFER_VIEW ibv{ibNative->resource->GetGPUVirtualAddress(), static_cast<UINT>(ibNative->bytes),
                                      desc.indexFormat == IndexFormat::Uint32 ? DXGI_FORMAT_R32_UINT
                                                                              : DXGI_FORMAT_R16_UINT};
    f.list->IASetVertexBuffers(0u, 1u, &vbv);
    f.list->IASetIndexBuffer(&ibv);

    if (desc.useDirectDrawInstead) {
        f.list->DrawIndexedInstanced(desc.directIndexCount, desc.directInstanceCount, 0u, 0, 0u);
    } else {
        f.list->ExecuteIndirect(p.drawIndexedSignature, 1u, indNative->resource, desc.indirectOffset, nullptr, 0u);
    }

    r = p.Send(f, 0u);
    if (r.IsOk())
        r = p.Wait(f.fence);
    if (r.IsErr())
        return r;

    for (auto& obj : p.objects) {
        if (!obj.resource)
            continue;
        if (obj.copied)
            obj.modified = 0u;
        obj.state = obj.kind == ResourceKind::Buffer ? D3D12_RESOURCE_STATE_COMMON : obj.candidate;
    }
    return Ok();
}
