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

[[nodiscard]] Result<void> MountBuiltins(Renderer2DImpl& impl, rhi::IDevice& device) noexcept {
    const auto initialized = InitializeShaderLibraryInternal(impl, device);
    if (initialized.IsErr()) {
        return initialized;
    }
    auto& state = *impl.projectWarmup;
    const auto& manifest = state.package;
    const shader::NamedBundleBytes bundle{manifest.Stage(0u)->bundlePath.View(), state.cachedWarmupBundleBytes.AsSpan()};
    const auto mounted = state.shaderLibrary->MountPackageV2(
        manifest, Span<const shader::NamedBundleBytes>(&bundle, 1u), &state.lease);
    if (mounted.IsErr()) {
        return mounted.GetError();
    }
    return Result<void>::Success();
}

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
    // Unified container validation (P02 / TD-019): require all core Runtime2D builtins while
    // permitting validated extended layouts (48B+4B, 20B+64B analytic, param pages, curve textures,
    // OffscreenFbo orientation), project shaderPasses, and optional non-ESSL compute pipelines.
    const auto profile = rhi::ResolveGraphicsProfile(manifest.Target(), manifest.BackendName());
    if (manifest.BuildId() != impl.buildId.View() || profile == rhi::GraphicsProfile::Invalid ||
        profile != BuiltinGraphicsProfile() || config.device->GetBackendType() != rhi::GraphicsBackend(profile) ||
        manifest.StageCount() < 4u || manifest.ProgramCount() < 2u || manifest.PipelineCount() < kBuiltinCount ||
        manifest.BuiltinPipelines().Size() < kBuiltinCount || manifest.UseCount() < kBuiltinCount ||
        (manifest.Profile().isEssl && (manifest.ComputePipelineCount() != 0u || manifest.ComputeUseCount() != 0u))) {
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
        const bool badOrientation =
            (stage.stage != rhi::ShaderStage::Vertex && stage.outputOrientation != shader::ShaderSurfaceKind::Direct);
        if (stage.bundlePath.View() != path || badOrientation ||
            (!manifest.Profile().isMetal && stage.entryPoint.View() != entry)) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "wrong shader stage", 63u);
        }
    }
    // Validate every graphics pipeline & compute pipeline/pairing before retaining bundle bytes.
    for (size_t i = 0u; i < manifest.PipelineCount(); ++i) {
        if (shader::ValidateUnifiedGraphicsPipeline(manifest, i).IsErr()) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "invalid graphics pipeline contract", 63u);
        }
    }
#if !defined(__EMSCRIPTEN__) || defined(NOVA_SHADER_ENABLE_COMPUTE_PARSER)
    for (size_t i = 0u; i < manifest.ComputeUseCount(); ++i) {
        const auto& cu = *manifest.ComputeUse(i);
        if (shader::ValidateUnifiedComputePipeline(manifest, cu.computePipelineIndex).IsErr()) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "invalid compute pipeline contract", 63u);
        }
        if (cu.pairedGraphicsPipelineIndex != UINT32_MAX &&
            shader::ValidateComputeGraphicsPairing(manifest, cu.computePipelineIndex,
                                                   cu.pairedGraphicsPipelineIndex).IsErr()) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "invalid compute-graphics pairing", 63u);
        }
    }
#endif
    state.cachedWarmupBundleBytes.Clear();
    if (!state.cachedWarmupBundleBytes.Reserve(bytes.Size())) {
        return MakeRendererError(ErrorCode::OutOfMemory, "cannot retain builtin bundle", 64u);
    }
    for (size_t i = 0u; i < bytes.Size(); ++i) {
        (void)state.cachedWarmupBundleBytes.TryPushBack(bytes[i]);
    }
    // Validate the owned NVSH before creating any RHI resource. Warmup consumes this same lease.
    step = MountBuiltins(impl, *config.device);
    if (step.IsErr()) {
        return step;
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
    Array<uint32_t> byPipeline;
    Array<uint8_t> useMeshLayout;
    uint32_t coreReadyMask = 0u;
    render::PipelineCache cache{};

    explicit PackageSink(AllocatorContext alloc, const Renderer2DImpl::BuiltinTargets& inTargets) noexcept
        : targets(inTargets), byPipeline(alloc), useMeshLayout(alloc) {}

    static constexpr bool IsMesh(uint32_t id) noexcept { return id == 2u || id == 3u || id >= 7u; }

    // Map canonical pipeline indices to renderer handles by explicit use (never table order).
    // Requires all 10 core Direct Runtime2D builtins; validates any additional extended/project uses.
    [[nodiscard]] Result<void> ResolveUses(const shader::ShaderPackageManifest& manifest) noexcept {
        byPipeline.Clear();
        useMeshLayout.Clear();
        const size_t pipeCount = manifest.PipelineCount();
        if (!byPipeline.Reserve(pipeCount) || !useMeshLayout.Reserve(pipeCount)) {
            return MakeRendererError(ErrorCode::OutOfMemory, "package pipeline table alloc failed", 65u);
        }
        for (size_t i = 0u; i < pipeCount; ++i) {
            (void)byPipeline.TryPushBack(kBuiltinCount);
            const auto* pipe = manifest.Pipeline(i);
            uint8_t meshLike = 0u;
            if (pipe != nullptr) {
                for (size_t bi = 0u; bi < pipe->vertexBuffers.Size(); ++bi) {
                    const auto& vb = pipe->vertexBuffers[bi];
                    if (vb.slot == 0u && vb.stride == shader::kMeshVertexStrideBytes && !vb.perInstance) {
                        meshLike = 1u;
                        break;
                    }
                }
            }
            (void)useMeshLayout.TryPushBack(meshLike);
        }

        uint32_t seenCore = 0u;
        for (size_t i = 0u; i < manifest.UseCount(); ++i) {
            const auto& use = *manifest.Use(i);
            if (use.pipelineIndex >= pipeCount) {
                return MakeRendererError(ErrorCode::IncompatibleContent, "use pipelineIndex out of bounds", 65u);
            }
            const auto& pipeline = *manifest.Pipeline(use.pipelineIndex);
            const auto& program = *manifest.Program(pipeline.programIndex);
            const auto& vs = *manifest.Stage(program.vsIndex);
            const auto& fs = *manifest.Stage(program.fsIndex);

            if (use.source == shader::PipelineUseSource::Project) {
                // TD-019 project shaderPasses: validate prefix reservation and unified contract.
                if (use.materialId.View().StartsWith(StringView("Runtime2D.")) ||
                    shader::ValidateUnifiedGraphicsPipeline(manifest, use.pipelineIndex).IsErr()) {
                    return MakeRendererError(ErrorCode::IncompatibleContent, "invalid project shader pass use", 65u);
                }
                continue;
            }

            // Check if this Builtin use matches one of the 10 core Direct Runtime2D builtins.
            uint32_t id = 0u;
            while (id < kBuiltinCount && use.materialId.View() != StringView(BuiltinName(id))) {
                ++id;
            }
            if (id < kBuiltinCount && vs.outputOrientation == shader::ShaderSurfaceKind::Direct &&
                use.passId.View() == StringView("main") && use.tier == shader::WarmupTier::Bootstrap &&
                use.sceneId.View().IsEmpty()) {
                if ((seenCore & (1u << id)) != 0u) {
                    return MakeRendererError(ErrorCode::IncompatibleContent, "duplicate core builtin use", 65u);
                }
                const bool mesh = IsMesh(id);
                if (use.slotCountK != (mesh ? 1u : 4u) ||
                    vs.request.shaderId.View() != StringView(mesh ? "Runtime2D.mesh.vertex" : "Runtime2D.quad.vertex") ||
                    fs.request.shaderId.View() != StringView(mesh ? "Runtime2D.mesh.fragment" : "Runtime2D.quad.fragment") ||
                    vs.request.sourceEntry.View() != StringView("vertexMain") ||
                    fs.request.sourceEntry.View() != StringView("fragmentMain")) {
                    return MakeRendererError(ErrorCode::IncompatibleContent, "wrong builtin program", 66u);
                }
                seenCore |= 1u << id;
                byPipeline.Data()[use.pipelineIndex] = id;
                useMeshLayout.Data()[use.pipelineIndex] = mesh ? 1u : 0u;
                continue;
            }

            // Extended builtin (OffscreenFbo orientation, Screen blend, AnalyticParticle, Mask, etc.):
            // must carry Runtime2D. prefix and pass unified contract validation.
            if (!use.materialId.View().StartsWith(StringView("Runtime2D.")) ||
                shader::ValidateUnifiedGraphicsPipeline(manifest, use.pipelineIndex).IsErr()) {
                return MakeRendererError(ErrorCode::IncompatibleContent, "invalid builtin use", 65u);
            }
        }

        const uint32_t allCoreMask = (1u << kBuiltinCount) - 1u;
        if (seenCore != allCoreMask) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "missing required core builtin uses", 65u);
        }
        return Result<void>::Success();
    }

    static Result<rhi::PipelineLayoutHandle> Layout(void* context, const shader::ShaderPackageManifest&,
                                                    size_t index) noexcept {
        auto& sink = *static_cast<PackageSink*>(context);
        if (index >= sink.useMeshLayout.Size()) {
            return Result<rhi::PipelineLayoutHandle>::Failure(
                MakeRendererError(ErrorCode::InvalidArgument, "pipeline layout index out of range", 67u));
        }
        return Result<rhi::PipelineLayoutHandle>::Success(
            sink.useMeshLayout[index] != 0u ? sink.targets.meshLayout : sink.targets.quadLayout);
    }

    static Result<shader::PipelineSinkResult> Create(void* context, const shader::ShaderPackageManifest& manifest,
                                                      size_t index, const rhi::RenderPipelineDesc& desc,
                                                      shader::PackageLeaseToken lease) noexcept {
        auto& sink = *static_cast<PackageSink*>(context);
        if (index >= sink.byPipeline.Size() || desc.programDesc == nullptr) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "invalid pipeline sink index", 67u);
        }
        const uint32_t id = sink.byPipeline[index];
        if (id < kBuiltinCount) {
            const bool mesh = IsMesh(id);
            const BlendSpec& blend = kBlends[id < 4u ? id % 2u : (mesh ? id - 5u : id - 2u)];
            if (sink.targets.outputs[id]->IsValid() || desc.colorTargets.Size() != 1u ||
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
        } else {
            if (shader::ValidateUnifiedGraphicsPipeline(manifest, index).IsErr()) {
                return MakeRendererError(ErrorCode::IncompatibleContent, "invalid extended pipeline", 67u);
            }
        }
        auto acquired = sink.cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, desc,
                                                  render::PipelineLeaseTag{lease.id, lease.generation});
        if (acquired.IsErr()) {
            return acquired.GetError();
        }
        const auto& pso = acquired.Value();
        if (id < kBuiltinCount) {
            *sink.targets.outputs[id] = pso.handle;
            sink.coreReadyMask |= (1u << id);
        }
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
    PackageSink sink(impl.allocator, targets);
    auto step = sink.ResolveUses(manifest);
    // Device teardown drops the old lease but retains the verified package inputs.
    if (step.IsOk() && !state.lease.IsValid()) {
        step = MountBuiltins(impl, device);
    }
    if (step.IsOk()) {
        step = sink.cache.Initialize(impl.allocator, device);
    }
    if (step.IsErr()) {
        return step;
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
    const uint32_t allCoreMask = (1u << kBuiltinCount) - 1u;
    if (warmed.Value().builtinPipelinesReady < kBuiltinCount || warmed.Value().distinctPrograms < 2u ||
        sink.coreReadyMask != allCoreMask) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "incomplete builtin warmup", 70u);
    }
    impl.warmupStats.diskCacheCompatible = warmed.Value().diskCacheCompatible;
    impl.warmupStats.diskCacheResetRequired = warmed.Value().diskCacheResetRequired;
    return Result<void>::Success();
}
