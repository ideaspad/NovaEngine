// Included inside nova::rhi after the Objective-C++ private resource table.
// The only supported ABI is a closed, offline-compiled indexed quad program.
Result<void> MetalDevice::ConfigureComputeDraw(const ShaderModuleDesc& kernel, const ShaderModuleDesc& vertex,
                                               const ShaderModuleDesc& fragment, bool allowIndirect) {
    if (!m_impl || IsLost() || !m_impl->session.active || m_impl->compute || m_impl->chain.IsValid() ||
        m_impl->session.submittedSequence != 0) {
        return MakeError(ErrorCode::InvalidState, "Metal compute activation outside device startup");
    }
    if (kernel.stage != ShaderStage::Compute || vertex.stage != ShaderStage::Vertex ||
        fragment.stage != ShaderStage::Fragment || kernel.metalBindings.Size() != 3 ||
        vertex.metalBindings.Size() != 1 || !fragment.metalBindings.IsEmpty() ||
        !kernel.metalBindings.Data() || !vertex.metalBindings.Data()) {
        return MakeError(ErrorCode::IncompatibleContent, "Metal compute draw stages");
    }
    for (u32 slot = 0; slot < 4; ++slot) {
        const auto& remap = slot == 3 ? vertex.metalBindings.Data()[0] : kernel.metalBindings.Data()[slot];
        if (remap.group || remap.binding != (slot == 3 ? 0u : slot) || remap.element || remap.kind != 1 ||
            remap.index != (slot == 3 ? 2u : slot)) {
            return MakeError(ErrorCode::IncompatibleContent, "Metal compute draw bindings", slot);
        }
    }
    Impl& impl = *m_impl;
    const auto negotiated = metal::ComputeDrawCaps(impl.session.caps.probe, allowIndirect);
    if (!negotiated.ready || !negotiated.effectiveCompute || !negotiated.effectiveStorageBuffer ||
        negotiated.effectiveCaps.limits.maxComputeWorkgroupSizeX < metal::kGroupSize) {
        return MakeError(ErrorCode::UnsupportedPlatform, "Metal compute admission");
    }

    // DeviceBase checks stage capabilities during module creation. No callback or
    // render work can observe the tentative caps on this main-thread-only device.
    const auto load = [&](const ShaderModuleDesc& desc, id<MTLFunction> __strong& function) -> Result<void> {
        auto shader = CreateShaderModule(desc);
        if (shader.IsErr()) {
            return shader.GetError();
        }
        Native* object = impl.Find(ResourceKind::ShaderModule, shader.Value().value);
        function = object ? object->function : nil;
        return DestroyShaderModule(shader.Value());
    };
    id<MTLFunction> cs = nil, vs = nil, fs = nil;
    m_caps = negotiated.effectiveCaps;
    auto result = load(kernel, cs);
    if (result.IsOk()) {
        result = load(vertex, vs);
    }
    if (result.IsOk()) {
        result = load(fragment, fs);
    }
    m_caps = impl.session.caps.effectiveCaps;
    if (result.IsErr()) {
        return result;
    }
    if (!cs || !vs || !fs) {
        return MakeError(ErrorCode::IncompatibleContent, "Metal compute function missing");
    }
    NSError* error = nil;
    id<MTLComputePipelineState> compute = [impl.device newComputePipelineStateWithFunction:cs error:&error];
    if (!compute || compute.maxTotalThreadsPerThreadgroup < metal::kGroupSize ||
        impl.session.caps.probe.maxThreadgroupMemoryLength.origin != metal::ValueOrigin::LiveQueried ||
        impl.session.caps.probe.maxThreadgroupMemoryLength.value == 0u ||
        compute.staticThreadgroupMemoryLength > impl.session.caps.probe.maxThreadgroupMemoryLength.value) {
        impl.diagnostics->lastError = error.code;
        return MakeError(ErrorCode::UnsupportedPlatform, "Metal compute pipeline");
    }
    MTLRenderPipelineDescriptor* pipeline = [MTLRenderPipelineDescriptor new];
    if (!pipeline) {
        return MakeError(ErrorCode::OutOfMemory, "Metal compute draw descriptor");
    }
    pipeline.vertexFunction = vs;
    pipeline.fragmentFunction = fs;
    MTLRenderPipelineColorAttachmentDescriptor* color = pipeline.colorAttachments[0];
    color.pixelFormat = MTLPixelFormatRGBA8Unorm;
    color.blendingEnabled = YES;
    color.sourceRGBBlendFactor = color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationRGBBlendFactor = color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    id<MTLRenderPipelineState> draw = [impl.device newRenderPipelineStateWithDescriptor:pipeline error:&error];
    if (!draw) {
        impl.diagnostics->lastError = error.code;
        return MakeError(ErrorCode::UnsupportedPlatform, "Metal compute draw pipeline");
    }
    constexpr u16 indices[metal::kIndexCount] = {0, 1, 2, 2, 1, 3};
    id<MTLBuffer> quad = [impl.device newBufferWithBytes:indices length:sizeof(indices)
                                               options:MTLResourceStorageModeShared];
    if (!quad) {
        return MakeError(ErrorCode::OutOfMemory, "Metal compute draw index buffer");
    }
    impl.compute = compute;
    impl.computeDraw = draw;
    impl.quadIndices = quad;
    impl.session.caps = negotiated;
    m_caps = negotiated.effectiveCaps;
    return Result<void>::Success();
}

Result<SubmissionToken> MetalDevice::ExecuteComputeDraw(const metal::ComputeDraw& draw) {
    Poll();
    if (!m_impl || IsLost() || !m_impl->session.active || !m_impl->compute || !m_impl->computeDraw) {
        return MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal compute unavailable");
    }
    Impl& impl = *m_impl;
    if (impl.count >= kFlightCount - 1u) {
        return MakeError(ErrorCode::OutOfCapacity, "Metal compute queue");
    }
    const auto instanceInfo = GetBufferDesc(draw.instances);
    const auto argumentInfo = GetBufferDesc(draw.arguments);
    Native* state = impl.Find(ResourceKind::Buffer, draw.instances.value);
    Native* args = impl.Find(ResourceKind::Buffer, draw.arguments.value);
    Native* target = impl.Find(ResourceKind::TextureView, draw.color.value);
    if (!state || !args || !target || !target->texture || !instanceInfo || !argumentInfo ||
        target->texture.pixelFormat != MTLPixelFormatRGBA8Unorm || target->texture.sampleCount != 1 ||
        !(target->texture.usage & MTLTextureUsageRenderTarget) || !(target->texture.usage & MTLTextureUsageShaderRead) ||
        target->texture.mipmapLevelCount != 1) {
        return MakeError(ErrorCode::InvalidArgument, "Metal compute resources");
    }
    u32 groups = 0;
    const auto check = metal::CheckDraw(impl.session.caps, GetEpoch(), draw, instanceInfo.Value(), argumentInfo.Value(),
                                       static_cast<u32>(impl.compute.maxTotalThreadsPerThreadgroup),
                                       static_cast<u32>(impl.compute.staticThreadgroupMemoryLength), groups);
    if (check != metal::ComputeContractError::Ok) {
        return MakeError(ErrorCode::InvalidArgument, metal::ComputeContractErrorName(check));
    }

    // Publish the exact color clear/store through DeviceBase so ordinary texture
    // consumers see a written subresource and the same monotonic submission token.
    // Private scratch is never exported. The retaining command owns all three
    // native buffers until the completion callback, including after shell retire.
    CommandEncoder& encoder = impl.computeEncoder;
    CommandEncoderDescriptor capacity{};
    capacity.arenaCapacityBytes = 4096;
    capacity.commandLimit = 2;
    auto recorded = encoder.Initialize(*this, m_allocator, capacity);
    if (!recorded) {
        return recorded.GetError();
    }
    RenderPassColorAttachment attachment{};
    attachment.view = draw.color;
    attachment.loadOp = LoadOp::Clear;
    attachment.storeOp = StoreOp::Store;
    attachment.clearValue = {0, 0, 0, 0};
    RenderPassDesc pass{};
    pass.colorAttachments = {&attachment, 1};
    recorded = encoder.BeginRenderPass(pass);
    if (recorded) {
        recorded = encoder.EndRenderPass();
    }
    if (!recorded) {
        encoder.Abort();
        return recorded.GetError();
    }
    auto& stream = impl.computeStream;
    recorded = encoder.FinishInto(stream);
    if (!recorded) {
        return recorded.GetError();
    }
    SubmissionToken candidate{};
    const auto ready = PrepareSubmission(stream, candidate);
    if (!ready) {
        return ready.GetError();
    }
    id<MTLCommandBuffer> command = [impl.queue commandBuffer];
    NovaMetalEvent* event = [NovaMetalEvent new];
    MTLRenderPassDescriptor* render = [MTLRenderPassDescriptor renderPassDescriptor];
    if (!command || !event || !render) {
        return MakeError(ErrorCode::OutOfMemory, "Metal compute command");
    }
    id<MTLComputeCommandEncoder> sim = [command computeCommandEncoder];
    if (!sim) {
        return MakeError(ErrorCode::OutOfMemory, "Metal compute encoder");
    }
    [sim setComputePipelineState:impl.compute];
    [sim setBuffer:state->buffer offset:0 atIndex:0];
    [sim setBuffer:args->buffer offset:0 atIndex:1];
    [sim setBytes:draw.constants.Data() length:draw.constants.Size() atIndex:2];
    [sim dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(metal::kGroupSize, 1, 1)];
    [sim endEncoding];

    // Tracked buffers, sequential encoders on one queue. No CPU readback or
    // wait between compute writes and vertex/indirect reads.
    render.colorAttachments[0].texture = target->texture;
    render.colorAttachments[0].loadAction = MTLLoadActionClear;
    render.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    render.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> raster = [command renderCommandEncoderWithDescriptor:render];
    if (!raster) {
        return MakeError(ErrorCode::OutOfMemory, "Metal compute raster encoder");
    }
    [raster setRenderPipelineState:impl.computeDraw];
    [raster setVertexBuffer:state->buffer offset:0 atIndex:2];
    if (draw.indirect) {
        [raster drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt16
                        indexBuffer:impl.quadIndices indexBufferOffset:0 indirectBuffer:args->buffer indirectBufferOffset:0];
    } else {
        [raster drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:metal::kIndexCount indexType:MTLIndexTypeUInt16
                        indexBuffer:impl.quadIndices indexBufferOffset:0 instanceCount:draw.count];
    }
    [raster endEncoding];
    impl.Commit(command, event, candidate, false);
    const SubmissionToken published = PublishSubmission(stream, candidate);
    (void)impl.session.RecordSubmission(published);
    impl.diagnostics->submitted = published.value;
    ++impl.diagnostics->computeDispatches;
    if (draw.indirect) {
        ++impl.diagnostics->indirectDraws;
    } else {
        ++impl.diagnostics->directDraws;
    }
    return published;
}
