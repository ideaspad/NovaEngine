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
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return Result<ShaderModuleHandle>::Failure(ready.GetError());
    const char* reason = "expected DXIL";
    const Span<const u8> bytes(reinterpret_cast<const u8*>(d.source.Data()), d.source.Size());
    if (!ValidateDxilContainer(bytes, d.stage, reason))
        return Fail<ShaderModuleHandle>(reason, ErrorCode::InvalidArgument);
    return DeviceBase::CreateShaderModule(d);
}
Result<PipelineLayoutHandle> D3D12Device::CreatePipelineLayout(const PipelineLayoutDesc& d) {
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return Result<PipelineLayoutHandle>::Failure(ready.GetError());
    auto h = DeviceBase::CreatePipelineLayout(d);
    if (h.IsErr())
        return h;
    auto* n = m_impl->Find(ResourceKind::PipelineLayout, h.Value().value, true);
    auto r = n ? m_impl->BuildLayout(*n, d) : Fail("root signature budget");
    if (r.IsErr()) {
        if (n)
            m_impl->Release(*n);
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
    auto ready = EnsureOperational();
    if (ready.IsErr())
        return Result<RenderPipelineHandle>::Failure(ready.GetError());
    auto h = DeviceBase::CreateRenderPipeline(d);
    if (h.IsErr())
        return h;
    auto* n = m_impl->Find(ResourceKind::RenderPipeline, h.Value().value, true);
    auto r = n ? m_impl->BuildPipeline(*n, *GetRenderPipelineInfo(h.Value()).Value()) : Fail("PSO budget");
    if (r.IsErr()) {
        if (n)
            m_impl->Release(*n);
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
    if (!layout || !layout->root || !vs || !ps || vs->desc.stage != ShaderStage::Vertex ||
        ps->desc.stage != ShaderStage::Fragment || p.vertexAttributes.Size() > 16 || p.sampleCount != 1 ||
        p.colorTargetCount > 4 || (p.colorTargetCount == 0u && p.depthFormat == Format::Undefined))
        return Fail("invalid 2D PSO", ErrorCode::InvalidArgument);
    if (static_cast<u32>(p.primitive.cullMode) > static_cast<u32>(CullMode::Back) ||
        static_cast<u32>(p.primitive.topology) > static_cast<u32>(PrimitiveTopology::PointList))
        return Fail("invalid primitive state", ErrorCode::InvalidArgument);
    const auto& s = p.depthStencil;
    if (static_cast<u32>(s.depthCompare) > static_cast<u32>(CompareOp::Always) ||
        static_cast<u32>(s.stencilFront.compare) > static_cast<u32>(CompareOp::Always) ||
        static_cast<u32>(s.stencilBack.compare) > static_cast<u32>(CompareOp::Always) ||
        static_cast<u32>(s.stencilFront.failOp) > static_cast<u32>(StencilOp::DecrementWrap) ||
        static_cast<u32>(s.stencilFront.depthFailOp) > static_cast<u32>(StencilOp::DecrementWrap) ||
        static_cast<u32>(s.stencilFront.passOp) > static_cast<u32>(StencilOp::DecrementWrap) ||
        static_cast<u32>(s.stencilBack.failOp) > static_cast<u32>(StencilOp::DecrementWrap) ||
        static_cast<u32>(s.stencilBack.depthFailOp) > static_cast<u32>(StencilOp::DecrementWrap) ||
        static_cast<u32>(s.stencilBack.passOp) > static_cast<u32>(StencilOp::DecrementWrap))
        return Fail("invalid depth-stencil state", ErrorCode::InvalidArgument);
    if (p.depthFormat == Format::Undefined) {
        if (s.depthWriteEnabled || s.stencilEnabled)
            return Fail("depth/stencil enabled without depth format", ErrorCode::InvalidArgument);
    } else {
        if (!IsDepthFormat(p.depthFormat) || NativeFormat(p.depthFormat) == DXGI_FORMAT_UNKNOWN ||
            !owner.GetFormatCapabilities(p.depthFormat).renderAttachment)
            return Fail("unsupported depth format", ErrorCode::InvalidArgument);
        if (s.stencilEnabled && p.depthFormat != Format::D24UnormS8Uint)
            return Fail("stencil enabled without stencil format", ErrorCode::InvalidArgument);
    }
    d.pRootSignature = layout->root;
    d.VS = {vs->desc.source.Data(), vs->desc.source.Size()};
    d.PS = {ps->desc.source.Data(), ps->desc.source.Size()};
    D3D12_INPUT_ELEMENT_DESC attrs[16]{};
    u32 seenLocationMask = 0u;
    for (size_t i = 0; i < p.vertexAttributes.Size(); ++i) {
        auto& a = p.vertexAttributes.Data()[i];
        bool foundBuffer = false;
        bool instance = false;
        for (size_t j = 0; j < p.vertexBuffers.Size(); ++j) {
            if (p.vertexBuffers.Data()[j].slot == a.bufferSlot) {
                foundBuffer = true;
                instance = p.vertexBuffers.Data()[j].perInstance;
                break;
            }
        }
        const DXGI_FORMAT attrFmt = AttributeFormat(a.format);
        if (!foundBuffer || attrFmt == DXGI_FORMAT_UNKNOWN || a.location >= 16 || a.offset > UINT32_MAX ||
            a.bufferSlot >= D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT ||
            (seenLocationMask & (1u << a.location)) != 0u)
            return Fail("attribute range or layout mismatch", ErrorCode::InvalidArgument);
        seenLocationMask |= (1u << a.location);
        attrs[i] = {"TEXCOORD",
                    a.location,
                    attrFmt,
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
        const Format cf = p.colorFormats[i];
        const DXGI_FORMAT nf = NativeFormat(cf);
        const FormatCapabilities fc = owner.GetFormatCapabilities(cf);
        if (nf == DXGI_FORMAT_UNKNOWN || IsDepthFormat(cf) || !fc.renderAttachment)
            return Fail("unsupported color target format", ErrorCode::InvalidArgument);
        d.RTVFormats[i] = nf;
        const auto& c = p.colorTargets[i];
        if (static_cast<u32>(c.blend.color.srcFactor) > static_cast<u32>(BlendFactor::OneMinusDstAlpha) ||
            static_cast<u32>(c.blend.color.dstFactor) > static_cast<u32>(BlendFactor::OneMinusDstAlpha) ||
            static_cast<u32>(c.blend.color.operation) > static_cast<u32>(BlendOp::Max) ||
            static_cast<u32>(c.blend.alpha.srcFactor) > static_cast<u32>(BlendFactor::OneMinusDstAlpha) ||
            static_cast<u32>(c.blend.alpha.dstFactor) > static_cast<u32>(BlendFactor::OneMinusDstAlpha) ||
            static_cast<u32>(c.blend.alpha.operation) > static_cast<u32>(BlendOp::Max))
            return Fail("invalid blend state", ErrorCode::InvalidArgument);
        if (c.blend.enabled && !fc.blendable)
            return Fail("non-blendable color target format", ErrorCode::InvalidArgument);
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
            const u64 logicalCap = n ? (n->logicalBytes ? n->logicalBytes : n->bytes) : 0u;
            if (!n || r.offset % 256 || r.offset >= logicalCap)
                return Fail("invalid CBV");
            if (r.size != UINT64_MAX && (r.size == 0u || r.size > logicalCap - r.offset))
                return Fail("CBV range");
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
