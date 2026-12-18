// Renderer2D private implementation. The package owns all CPU data needed after a device epoch change.
#if (defined(NOVA_BACKEND_WEBGL2) + defined(NOVA_BACKEND_GLES3) + defined(NOVA_BACKEND_VULKAN) + \
     defined(NOVA_BACKEND_D3D12) + defined(NOVA_BACKEND_METAL)) > 1
#error The renderer can only consume one compiled graphics profile
#endif

// Match the selected build independently of the package. GLES3 and WebGL2 share
// a payload family, so the numeric device backend cannot disambiguate them.
[[nodiscard]] constexpr rhi::GraphicsProfile BuiltinGraphicsProfile() noexcept {
#if defined(NOVA_BACKEND_GLES3)
    return rhi::GraphicsProfile::AndroidGLES3;
#elif defined(NOVA_BACKEND_VULKAN)
    return rhi::GraphicsProfile::AndroidVulkan;
#elif defined(NOVA_BACKEND_D3D12)
    return rhi::GraphicsProfile::WindowsD3D12;
#elif defined(NOVA_BACKEND_METAL)
    return rhi::GraphicsProfile::IosMetal;
#elif defined(NOVA_BACKEND_WEBGL2) || defined(__EMSCRIPTEN__)
    return rhi::GraphicsProfile::WebWebGL2;
#else
    return rhi::GraphicsProfile::Invalid;
#endif
}

[[nodiscard]] bool IsBuiltinBundlePath(StringView path, StringView target, StringView backend) noexcept {
    // The parser has already validated the package-relative path syntax.
    for (StringView part : {StringView("shaders"), target, backend}) {
        if (path.Size() <= part.Size() || !path.StartsWith(part) || path[part.Size()] != '/') {
            return false;
        }
        path = path.Substr(part.Size() + 1u, path.Size() - part.Size() - 1u);
    }
    return path.Size() > 5u && path.EndsWith(StringView(".nvsh")) && memchr(path.Data(), '/', path.Size()) == nullptr;
}

[[nodiscard]] R2D_NOINLINE Result<void> WarmupBuiltins(Renderer2DImpl& impl, rhi::IDevice& device,
                                                       const Renderer2DImpl::BuiltinTargets& targets) noexcept;

[[nodiscard]] Result<void> PrepareBuiltins(Renderer2DImpl& impl, const Renderer2DConfig& config) noexcept {
    const Span<const uint8_t> json = config.shaderManifestV2;
    const Span<const uint8_t> bytes = config.builtinNvsh;
    if (json.Data() == nullptr || json.IsEmpty() || json.Size() > shader::kMaxShaderPackageBytes ||
        bytes.Data() == nullptr || bytes.IsEmpty() || bytes.Size() > shader::kMaxBundleBytes ||
        config.buildId.IsEmpty()) {
        return MakeRendererError(ErrorCode::InvalidArgument, "incomplete shader package", 60u);
    }
    Result<void> step = EnsureProjectWarmupStateInternal(impl);
    if (step.IsErr()) {
        return step;
    }
    auto& state = *impl.projectWarmup;
    auto& manifest = state.package;
    step = manifest.LoadFromCanonicalJson(impl.allocator, StringView(reinterpret_cast<const char*>(json.Data()),
                                                                    json.Size()));
    if (step.IsErr()) {
        return step;
    }
    // These two layout families are the only built-in consumers. Never substitute
    // a builtin for a project use or ignore an unsupported extra pass in a formal package.
    const auto profile = rhi::ResolveGraphicsProfile(manifest.Target(), manifest.BackendName());
    if (manifest.BuildId() != impl.buildId.View() || profile == rhi::GraphicsProfile::Invalid ||
        profile != BuiltinGraphicsProfile() || config.device->GetBackendType() != rhi::GraphicsBackend(profile) ||
        manifest.StageCount() != 4u ||
        manifest.ProgramCount() != 2u || manifest.PipelineCount() != kBuiltinCount ||
        manifest.BuiltinPipelines().Size() != kBuiltinCount || manifest.UseCount() != kBuiltinCount) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "unsupported shader package", 61u);
    }
    const StringView path = manifest.Stage(0u)->bundlePath.View();
    if (!IsBuiltinBundlePath(path, manifest.Target(), manifest.BackendName())) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "wrong builtin bundle", 62u);
    }
    for (size_t i = 0u; i < manifest.StageCount(); ++i) {
        const auto& stage = *manifest.Stage(i);
        // Metal entry names are assigned by the offline library and checked by G07.
        const StringView entry = manifest.Profile().isEssl ? StringView("main") : stage.request.sourceEntry.View();
        if (stage.bundlePath.View() != path || stage.outputOrientation != shader::ShaderSurfaceKind::Direct ||
            (!manifest.Profile().isMetal && stage.entryPoint.View() != entry)) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "wrong builtin stage", 63u);
        }
    }
    if (!state.cachedWarmupBundleBytes.Reserve(bytes.Size())) {
        return MakeRendererError(ErrorCode::OutOfMemory, "cannot retain builtin bundle", 64u);
    }
    for (size_t i = 0u; i < bytes.Size(); ++i) {
        (void)state.cachedWarmupBundleBytes.TryPushBack(bytes[i]);
    }
    // Install the two device-epoch callbacks only once the renderer owns both inputs.
    // Unconfigured module users need neither the package mount nor the v2 index rebuild.
    impl.warmupBuiltins = &WarmupBuiltins;
    impl.rebindProjectWarmup = [](Renderer2DImpl& renderer, rhi::IDevice& device) noexcept {
        return RebuildPipelineIndexInternal(renderer, device.GetEpoch());
    };
    return Result<void>::Success();
}

struct PackageSink {
    const Renderer2DImpl::BuiltinTargets& targets;
    uint32_t byPipeline[kBuiltinCount]{};
    render::PipelineCache cache{};

    // Map canonical pipeline indices to renderer handles by explicit builtin use, not table order.
    [[nodiscard]] Result<void> ResolveUses(const shader::ShaderPackageManifest& manifest) noexcept {
        uint32_t seen = 0u;
        for (size_t i = 0u; i < manifest.UseCount(); ++i) {
            const auto& use = *manifest.Use(i);
            uint32_t id = 0u;
            while (id < kBuiltinCount && use.materialId.View() != StringView(BuiltinName(id))) {
                ++id;
            }
            if (id == kBuiltinCount || (seen & (1u << id)) != 0u || use.pipelineIndex >= kBuiltinCount ||
                use.source != shader::PipelineUseSource::Builtin || use.tier != shader::WarmupTier::Bootstrap ||
                use.passId.View() != StringView("main") || !use.sceneId.View().IsEmpty()) {
                return MakeRendererError(ErrorCode::IncompatibleContent, "invalid builtin use", 65u);
            }
            seen |= 1u << id;
            byPipeline[use.pipelineIndex] = id;
            const auto& pipeline = *manifest.Pipeline(use.pipelineIndex);
            const auto& program = *manifest.Program(pipeline.programIndex);
            const auto& vs = *manifest.Stage(program.vsIndex);
            const auto& fs = *manifest.Stage(program.fsIndex);
            const bool mesh = IsMesh(id);
            if (use.slotCountK != (mesh ? 1u : 4u) ||
                vs.request.shaderId.View() != StringView(mesh ? "Runtime2D.mesh.vertex" : "Runtime2D.quad.vertex") ||
                fs.request.shaderId.View() != StringView(mesh ? "Runtime2D.mesh.fragment" : "Runtime2D.quad.fragment") ||
                vs.request.sourceEntry.View() != StringView("vertexMain") ||
                fs.request.sourceEntry.View() != StringView("fragmentMain")) {
                return MakeRendererError(ErrorCode::IncompatibleContent, "wrong builtin program", 66u);
            }
        }
        return Result<void>::Success();
    }

    static constexpr bool IsMesh(uint32_t id) noexcept { return id == 2u || id == 3u || id >= 7u; }

    static Result<rhi::PipelineLayoutHandle> Layout(void* context, const shader::ShaderPackageManifest&,
                                                    size_t index) noexcept {
        auto& sink = *static_cast<PackageSink*>(context);
        return Result<rhi::PipelineLayoutHandle>::Success(
            IsMesh(sink.byPipeline[index]) ? sink.targets.meshLayout : sink.targets.quadLayout);
    }

    static Result<shader::PipelineSinkResult> Create(void* context, const shader::ShaderPackageManifest&,
                                                      size_t index, const rhi::RenderPipelineDesc& desc,
                                                      shader::PackageLeaseToken lease) noexcept {
        auto& sink = *static_cast<PackageSink*>(context);
        const uint32_t id = sink.byPipeline[index];
        const bool mesh = IsMesh(id);
        const BlendSpec& blend = kBlends[id < 4u ? id % 2u : (mesh ? id - 5u : id - 2u)];
        if (sink.targets.outputs[id]->IsValid() || desc.programDesc == nullptr || desc.colorTargets.Size() != 1u ||
            desc.sampleCount != 1u || desc.primitive.topology != rhi::PrimitiveTopology::TriangleList ||
            desc.primitive.cullMode != rhi::CullMode::None || desc.primitive.frontFace != rhi::FrontFace::CounterClockwise ||
            desc.depthStencil.format != rhi::Format::Undefined || desc.depthStencil.depthWriteEnabled ||
            desc.depthStencil.depthCompare != rhi::CompareOp::Always || desc.depthStencil.stencilEnabled ||
            desc.vertexLayout.buffers.Size() != 1u || desc.vertexLayout.attributes.Size() != (mesh ? 3u : 5u) ||
            (mesh ? render::ValidateVertex2DLayout(desc.vertexLayout) :
                    render::ValidateInstance2DLayout(desc.vertexLayout)).IsErr()) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "invalid builtin pipeline", 67u);
        }
        const auto& target = desc.colorTargets[0];
        if (target.format != sink.targets.format || target.writeMask != 15u || target.blend.enabled != blend.enabled ||
            target.blend.color.srcFactor != blend.srcColor || target.blend.color.dstFactor != blend.dstColor ||
            target.blend.alpha.srcFactor != blend.srcAlpha || target.blend.alpha.dstFactor != blend.dstAlpha ||
            target.blend.color.operation != rhi::BlendOp::Add || target.blend.alpha.operation != rhi::BlendOp::Add) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "invalid builtin target", 68u);
        }
        auto acquired = sink.cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, desc,
                                                  render::PipelineLeaseTag{lease.id, lease.generation});
        if (acquired.IsErr()) {
            return acquired.GetError();
        }
        const auto& pso = acquired.Value();
        *sink.targets.outputs[id] = pso.handle;
        return Result<shader::PipelineSinkResult>::Success({pso.handle, pso.fromCache, pso.createUs});
    }
};

[[nodiscard]] R2D_NOINLINE Result<void> WarmupBuiltins(Renderer2DImpl& impl, rhi::IDevice& device,
                                                       const Renderer2DImpl::BuiltinTargets& targets) noexcept {
    auto& state = *impl.projectWarmup;
    const auto& manifest = state.package;
    if (device.GetBackendType() != manifest.Profile().nvshBackend) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "builtin device mismatch", 69u);
    }
    PackageSink sink{targets};
    auto step = sink.ResolveUses(manifest);
    if (step.IsOk()) {
        step = InitializeShaderLibraryInternal(impl, device);
    }
    if (step.IsOk()) {
        step = sink.cache.Initialize(impl.allocator, device);
    }
    if (step.IsErr()) {
        return step;
    }
    const shader::NamedBundleBytes bundle{manifest.Stage(0u)->bundlePath.View(), state.cachedWarmupBundleBytes.AsSpan()};
    const auto mounted = state.shaderLibrary->MountPackageV2(
        manifest, Span<const shader::NamedBundleBytes>(&bundle, 1u), &state.lease);
    if (mounted.IsErr()) {
        return mounted.GetError();
    }
    sink.cache.SetLeaseValidator({state.shaderLibrary,
        [](void* context, render::PipelineLeaseTag tag, rhi::u32 epoch) noexcept {
            return static_cast<shader::ShaderLibrary*>(context)->Leases().IsLive({tag.id, tag.generation}, epoch);
        }});
    // Outputs remain private until Initialize/RebindDevice commits. Both discard partial PSOs on failure.
    const auto warmed = state.shaderLibrary->WarmupPackageTier(
        manifest, state.lease, shader::WarmupTier::Bootstrap, {}, device.GetLimits(),
        shader::PipelinePrewarmSink{&sink, PackageSink::Layout, PackageSink::Create});
    if (warmed.IsErr()) {
        return warmed.GetError();
    }
    if (warmed.Value().builtinPipelinesReady != kBuiltinCount || warmed.Value().distinctPrograms != 2u) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "incomplete builtin warmup", 70u);
    }
    impl.warmupStats.diskCacheCompatible = warmed.Value().diskCacheCompatible;
    impl.warmupStats.diskCacheResetRequired = warmed.Value().diskCacheResetRequired;
    return Result<void>::Success();
}
