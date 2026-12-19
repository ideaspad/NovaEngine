namespace {
DXGI_FORMAT AttributeFormat(VertexFormat kind) {
    switch (kind) {
        case VertexFormat::Float32:
            return DXGI_FORMAT_R32_FLOAT;
        case VertexFormat::Float32x2:
            return DXGI_FORMAT_R32G32_FLOAT;
        case VertexFormat::Float32x3:
            return DXGI_FORMAT_R32G32B32_FLOAT;
        case VertexFormat::Float32x4:
            return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case VertexFormat::Uint8x4:
            return DXGI_FORMAT_R8G8B8A8_UINT;
        case VertexFormat::Uint16x2:
            return DXGI_FORMAT_R16G16_UINT;
        case VertexFormat::Uint16x4:
            return DXGI_FORMAT_R16G16B16A16_UINT;
        case VertexFormat::Uint32:
            return DXGI_FORMAT_R32_UINT;
        case VertexFormat::Unorm8x4:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    return DXGI_FORMAT_UNKNOWN;
}
D3D12_BLEND Blend(BlendFactor factor) {
    constexpr D3D12_BLEND values[] = {
        D3D12_BLEND_ZERO,       D3D12_BLEND_ONE,           D3D12_BLEND_SRC_COLOR,  D3D12_BLEND_INV_SRC_COLOR,
        D3D12_BLEND_SRC_ALPHA,  D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_DEST_COLOR,
        D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_DEST_ALPHA};
    return values[static_cast<u32>(factor)];
}
D3D12_DEPTH_STENCILOP_DESC Stencil(StencilFaceState s) {
    return {static_cast<D3D12_STENCIL_OP>(1 + static_cast<u32>(s.failOp)),
            static_cast<D3D12_STENCIL_OP>(1 + static_cast<u32>(s.depthFailOp)),
            static_cast<D3D12_STENCIL_OP>(1 + static_cast<u32>(s.passOp)),
            static_cast<D3D12_COMPARISON_FUNC>(1 + static_cast<u32>(s.compare))};
}
D3D12_TEXTURE_ADDRESS_MODE Address(AddressMode mode) {
    return mode == AddressMode::ClampToEdge    ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP
           : mode == AddressMode::MirrorRepeat ? D3D12_TEXTURE_ADDRESS_MODE_MIRROR
                                               : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
}
} // namespace

Result<ShaderModuleHandle> D3D12Device::CreateShaderModule(const ShaderModuleDesc& d) {
    // The offline validator and G07 check digest and container structure before publication.
    if ((d.stage != ShaderStage::Vertex && d.stage != ShaderStage::Fragment && d.stage != ShaderStage::Compute) ||
        d.source.Size() < 36 || memcmp(d.source.Data(), "DXBC", 4) != 0)
        return Fail<ShaderModuleHandle>("expected DXIL", ErrorCode::InvalidArgument);
    return DeviceBase::CreateShaderModule(d);
}
Result<PipelineLayoutHandle> D3D12Device::CreatePipelineLayout(const PipelineLayoutDesc& d) {
    auto h = DeviceBase::CreatePipelineLayout(d);
    if (h.IsErr())
        return h;
    auto* n = m_impl->Find(ResourceKind::PipelineLayout, h.Value().value, true);
    auto r = n ? m_impl->BuildLayout(*n, d) : Fail("root signature budget");
    if (r.IsErr()) {
        (void)DestroyPipelineLayout(h.Value());
        return Result<PipelineLayoutHandle>::Failure(r.GetError());
    }
    return h;
}
Result<void> D3D12Device::Impl::BuildLayout(Native& n, const PipelineLayoutDesc& layout) {
    D3D12_ROOT_PARAMETER params[kRootSlots]{};
    D3D12_DESCRIPTOR_RANGE ranges[kRootSlots]{};
    u32 count = 0;
    for (size_t i = 0; i < layout.layouts.Size(); ++i) {
        ErrorCode code{};
        auto* b = owner.m_bindGroupLayouts.Find(layout.layouts[i], code);
        if (!b || b->desc.group >= 4)
            return Fail("bad bind group layout");
        n.groupBase[b->desc.group] = count;
        for (size_t j = 0; j < b->desc.entries.Size(); ++j) {
            const auto& e = b->desc.entries.Data()[j];
            if (count >= kRootSlots || e.count != 1)
                return Fail("unsupported descriptor array or root budget");
            D3D12_DESCRIPTOR_RANGE_TYPE type{};
            switch (e.type) {
                case BindingType::UniformBuffer:
                    type = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
                    break;
                case BindingType::SampledTexture:
                case BindingType::ReadOnlyStorageBuffer:
                    type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                    break;
                case BindingType::StorageBuffer:
                    type = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                    break;
                case BindingType::Sampler:
                    type = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
                    break;
                default:
                    return Fail("unsupported binding type");
            }
            ranges[count] = {type, 1, e.binding, b->desc.group, 0};
            auto& p = params[count];
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p.DescriptorTable = {1, &ranges[count]};
            p.ShaderVisibility = e.visibility == ShaderStage::Vertex     ? D3D12_SHADER_VISIBILITY_VERTEX
                                 : e.visibility == ShaderStage::Fragment ? D3D12_SHADER_VISIBILITY_PIXEL
                                                                         : D3D12_SHADER_VISIBILITY_ALL;
            ++count;
        }
    }
    D3D12_ROOT_SIGNATURE_DESC desc{count, params, 0, nullptr,
                                   D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ID3DBlob *bytes = nullptr, *error = nullptr;
    HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, &error);
    Drop(error);
    if (SUCCEEDED(hr))
        hr = dev->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&n.root));
    Drop(bytes);
    return Status(hr, "root signature");
}
Result<RenderPipelineHandle> D3D12Device::CreateRenderPipeline(const RenderPipelineDesc& d) {
    auto h = DeviceBase::CreateRenderPipeline(d);
    if (h.IsErr())
        return h;
    auto* n = m_impl->Find(ResourceKind::RenderPipeline, h.Value().value, true);
    auto r = n ? m_impl->BuildPipeline(*n, *GetRenderPipelineInfo(h.Value()).Value()) : Fail("PSO budget");
    if (r.IsErr()) {
        (void)DestroyRenderPipeline(h.Value());
        return Result<RenderPipelineHandle>::Failure(r.GetError());
    }
    return h;
}
Result<void> D3D12Device::Impl::BuildPipeline(Native& n, const RenderPipelineInfo& p) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    auto* layout = Find(ResourceKind::PipelineLayout, p.layout.value);
    ErrorCode code{};
    auto* vs = owner.m_shaders.Find(p.vertexShader, code);
    auto* ps = owner.m_shaders.Find(p.fragmentShader, code);
    if (!layout || !vs || !ps || p.vertexAttributes.Size() > 16 || p.sampleCount != 1)
        return Fail("invalid 2D PSO");
    d.pRootSignature = layout->root;
    d.VS = {vs->desc.source.Data(), vs->desc.source.Size()};
    d.PS = {ps->desc.source.Data(), ps->desc.source.Size()};
    D3D12_INPUT_ELEMENT_DESC attrs[16]{};
    for (size_t i = 0; i < p.vertexAttributes.Size(); ++i) {
        auto& a = p.vertexAttributes.Data()[i];
        bool instance = false;
        for (size_t j = 0; j < p.vertexBuffers.Size(); ++j)
            if (p.vertexBuffers.Data()[j].slot == a.bufferSlot)
                instance = p.vertexBuffers.Data()[j].perInstance;
        if (a.location >= 16 || a.offset > UINT32_MAX)
            return Fail("attribute range");
        attrs[i] = {"TEXCOORD",
                    a.location,
                    AttributeFormat(a.format),
                    a.bufferSlot,
                    static_cast<u32>(a.offset),
                    instance ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                             : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                    instance ? 1u : 0u};
    }
    d.InputLayout = {attrs, static_cast<u32>(p.vertexAttributes.Size())};
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = static_cast<D3D12_CULL_MODE>(static_cast<u32>(p.primitive.cullMode) + 1);
    d.RasterizerState.FrontCounterClockwise = p.primitive.frontFace == FrontFace::CounterClockwise;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.DSVFormat = NativeFormat(p.depthFormat);
    const auto& s = p.depthStencil;
    auto& ds = d.DepthStencilState;
    ds.DepthEnable = p.depthFormat != Format::Undefined;
    ds.DepthWriteMask = s.depthWriteEnabled ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(static_cast<u32>(s.depthCompare) + 1);
    ds.StencilEnable = s.stencilEnabled;
    ds.StencilReadMask = static_cast<u8>(s.stencilReadMask);
    ds.StencilWriteMask = static_cast<u8>(s.stencilWriteMask);
    ds.FrontFace = Stencil(s.stencilFront);
    ds.BackFace = Stencil(s.stencilBack);
    d.BlendState.IndependentBlendEnable = TRUE;
    d.NumRenderTargets = p.colorTargetCount;
    for (u32 i = 0; i < p.colorTargetCount; ++i) {
        d.RTVFormats[i] = NativeFormat(p.colorFormats[i]);
        const auto& c = p.colorTargets[i];
        auto& t = d.BlendState.RenderTarget[i];
        t.BlendEnable = c.blend.enabled;
        t.RenderTargetWriteMask = c.writeMask;
        t.SrcBlend = Blend(c.blend.color.srcFactor);
        t.DestBlend = Blend(c.blend.color.dstFactor);
        t.BlendOp = static_cast<D3D12_BLEND_OP>(1 + static_cast<u32>(c.blend.color.operation));
        t.SrcBlendAlpha = Blend(c.blend.alpha.srcFactor);
        t.DestBlendAlpha = Blend(c.blend.alpha.dstFactor);
        t.BlendOpAlpha = static_cast<D3D12_BLEND_OP>(1 + static_cast<u32>(c.blend.alpha.operation));
    }
    d.PrimitiveTopologyType = p.primitive.topology == PrimitiveTopology::LineList ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE
                              : p.primitive.topology == PrimitiveTopology::PointList
                                  ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
                                  : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.SampleMask = UINT32_MAX;
    d.SampleDesc.Count = 1;
    return Status(dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&n.pso)), "CreateGraphicsPipelineState");
}
Result<void> D3D12Device::Impl::Bind(Frame& f, Native& root, const CommandSetBindGroupPayload& b) {
    ErrorCode code{};
    auto* group = owner.m_bindGroups.Find(b.bindGroup, code);
    if (!group || b.group >= 4 || group->group != b.group || b.dynamicOffsetCount)
        return Fail("invalid binding");
    for (size_t i = 0; i < group->entries.Size(); ++i) {
        auto& r = group->entries.Data()[i].resource;
        const bool sampler = r.kind == BindGroupResource::Kind::Sampler;
        auto& heap = sampler ? f.samplers : f.views;
        if (heap.next >= (sampler ? kSamplers : kResources))
            return Fail("descriptor budget", ErrorCode::OutOfCapacity);
        auto cpu = heap.Cpu(heap.next);
        if (sampler) {
            auto* entry = owner.m_samplers.Find(SamplerHandle(r.handle), code);
            if (!entry)
                return Fail("invalid sampler");
            const auto& s = entry->desc;
            D3D12_SAMPLER_DESC d{};
            d.Filter = D3D12_ENCODE_BASIC_FILTER(
                static_cast<UINT>(s.minFilter), static_cast<UINT>(s.magFilter), static_cast<UINT>(s.mipmapFilter),
                s.compareEnabled ? D3D12_FILTER_REDUCTION_TYPE_COMPARISON : D3D12_FILTER_REDUCTION_TYPE_STANDARD);
            d.AddressU = Address(s.addressU);
            d.AddressV = Address(s.addressV);
            d.AddressW = Address(s.addressW);
            d.MipLODBias = s.mipLodBias;
            d.MaxAnisotropy = 1;
            d.ComparisonFunc = static_cast<D3D12_COMPARISON_FUNC>(1 + static_cast<u32>(s.compare));
            d.MaxLOD = D3D12_FLOAT32_MAX;
            dev->CreateSampler(&d, cpu);
        } else if (r.kind == BindGroupResource::Kind::TextureView) {
            auto* n = View(TextureViewHandle(r.handle));
            if (!n || n->backbuffer || !n->resource)
                return Fail("invalid texture");
            Transition(f, *n,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            dev->CreateShaderResourceView(n->resource, nullptr, cpu);
        } else {
            auto* n = Find(ResourceKind::Buffer, r.handle);
            if (!n || r.offset % 256 || r.offset >= n->bytes)
                return Fail("invalid CBV");
            const u64 size = r.size == UINT64_MAX ? n->bytes - r.offset : Align(r.size, 256);
            if (!size || size > 65536 || size > n->bytes - r.offset)
                return Fail("CBV range");
            Transition(f, *n, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
            D3D12_CONSTANT_BUFFER_VIEW_DESC d{n->resource->GetGPUVirtualAddress() + r.offset, static_cast<u32>(size)};
            dev->CreateConstantBufferView(&d, cpu);
        }
        f.list->SetGraphicsRootDescriptorTable(root.groupBase[b.group] + static_cast<u32>(i), heap.Gpu(heap.next++));
    }
    return Ok();
}
