#include "graphics_internal.hpp"
#include "quad_shaders.hpp"

#include <stddef.h>

namespace nova::graphics::detail {
namespace {
#if defined(NOVA_BACKEND_WEBGL2)
constexpr auto kBackend = rhi::BackendType::WebGL2;
constexpr StringView kVertexEntry = "main";
constexpr StringView kFragmentEntry = "main";
#elif defined(NOVA_BACKEND_GLES3)
constexpr auto kBackend = rhi::BackendType::WebGL2;
constexpr StringView kVertexEntry = "main";
constexpr StringView kFragmentEntry = "main";
#elif defined(NOVA_BACKEND_VULKAN)
constexpr auto kBackend = rhi::BackendType::Vulkan;
constexpr StringView kVertexEntry = "main";
constexpr StringView kFragmentEntry = "main";
#elif defined(NOVA_BACKEND_D3D12)
constexpr auto kBackend = rhi::BackendType::D3D12;
constexpr StringView kVertexEntry = "vs";
constexpr StringView kFragmentEntry = "ps";
#elif defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL)
constexpr auto kBackend = rhi::BackendType::Metal;
constexpr StringView kVertexEntry = "vs";
constexpr StringView kFragmentEntry = "ps";
#else
#error "Select a supported graphics backend and its matching quad shaders."
#endif

Status PipelineError(ErrorCode error) noexcept {
    switch (error) {
        case ErrorCode::UnsupportedPlatform:
            return Status::Unsupported;
        case ErrorCode::OutOfCapacity:
        case ErrorCode::OutOfMemory:
            return Status::Capacity;
        case ErrorCode::DeviceLost:
        case ErrorCode::SurfaceLost:
            return Status::Unavailable;
        default:
            return Status::Failed;
    }
}

Result<rhi::RenderPipelineHandle> CreateRaster(rhi::IDevice& gpu, const Pipeline& pipeline, bool blend) noexcept {
    static_assert(sizeof(Vertex) == 48 && offsetof(Vertex, bounds) == 32);
    constexpr rhi::VertexBufferLayout buffer{0, sizeof(Vertex), false};
    constexpr rhi::VertexAttribute attributes[] = {
        {0, 0, rhi::VertexFormat::Float32x2, offsetof(Vertex, x)},
        {1, 0, rhi::VertexFormat::Float32x2, offsetof(Vertex, u)},
        {2, 0, rhi::VertexFormat::Float32x4, offsetof(Vertex, rgba)},
        {3, 0, rhi::VertexFormat::Float32x4, offsetof(Vertex, bounds)},
    };
    rhi::ColorTargetState target{};
    target.format = rhi::Format::RGBA8Unorm;
    target.blend.enabled = blend;
    target.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha};
    target.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha};

    rhi::RenderPipelineDesc desc{};
    desc.layout = pipeline.root;
    desc.vertexShader = pipeline.vertex;
    desc.fragmentShader = pipeline.fragment;
    desc.vertexLayout = {{&buffer, 1}, {attributes, 4}};
    desc.primitive.topology = rhi::PrimitiveTopology::TriangleList;
    desc.primitive.cullMode = rhi::CullMode::None;
    desc.colorTargets = {&target, 1};
#if defined(NOVA_BACKEND_WEBGL2) || defined(NOVA_BACKEND_GLES3)
    // OpenGL ES / WebGL2 link a combined sampler even for texelFetch. Require the
    // reflected fragment uniform and bind image 0 and sampler 1 to texture unit 0.
    rhi::PipelineCombinedSamplerMapping mapping{};
    mapping.samplerBinding = 1;
    mapping.visibility = rhi::ShaderStage::Fragment;
    mapping.aliases[0] = {rhi::ShaderStage::Fragment, "uTexture"};
    mapping.aliasCount = 1;
    constexpr rhi::PipelineShaderInputDesc inputs[] = {
        {0, rhi::ShaderScalarType::Float32, 2},
        {1, rhi::ShaderScalarType::Float32, 2},
        {2, rhi::ShaderScalarType::Float32, 4},
        {3, rhi::ShaderScalarType::Float32, 4},
    };
    rhi::PipelineProgramDesc program{};
    program.targetBackend = kBackend;
    program.outputOrientation = rhi::PipelineOutputOrientation::Direct;
    program.inputs = {inputs, 4};
    program.combinedSamplers = {&mapping, 1};
    desc.programDesc = &program;
#elif defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL)
    // MetalDevice requires explicit vertex input layout, per-stage Metal binding
    // remaps, and offline metallib SHA-256 digests; Direct orientation compiles
    // both offscreen RGBA8 and onscreen BGRA8 render pipeline states.
    constexpr rhi::PipelineShaderInputDesc inputs[] = {
        {0, rhi::ShaderScalarType::Float32, 2},
        {1, rhi::ShaderScalarType::Float32, 2},
        {2, rhi::ShaderScalarType::Float32, 4},
        {3, rhi::ShaderScalarType::Float32, 4},
    };
    constexpr rhi::PipelineMetalBinding metalBindings[] = {
        {rhi::ShaderStage::Fragment, 0u, 0u, 0u, rhi::BindingType::SampledTexture, 0u},
    };
    rhi::PipelineProgramDesc program{};
    program.targetBackend = kBackend;
    program.outputOrientation = rhi::PipelineOutputOrientation::Direct;
    static_assert(sizeof(kVertexShaderDigest) == sizeof(program.vertexPayloadDigest.bytes));
    static_assert(sizeof(kFragmentShaderDigest) == sizeof(program.fragmentPayloadDigest.bytes));
    for (size_t i = 0; i < sizeof(program.vertexPayloadDigest.bytes); ++i) {
        program.vertexPayloadDigest.bytes[i] = kVertexShaderDigest[i];
        program.fragmentPayloadDigest.bytes[i] = kFragmentShaderDigest[i];
    }
    program.inputs = {inputs, 4};
    program.metalBindings = {metalBindings, 1};
    desc.programDesc = &program;
#endif
    return gpu.CreateRenderPipeline(desc);
}

Status BuildPipeline(rhi::IDevice& gpu, Pipeline& pipeline) noexcept {
    constexpr rhi::BindingLayoutEntry bindings[] = {
        {0, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment},
#if defined(NOVA_BACKEND_WEBGL2) || defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN)
        {1, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment},
#endif
    };
    const auto layout = gpu.CreateBindGroupLayout({{}, 0, {bindings, sizeof(bindings) / sizeof(bindings[0])}});
    if (layout.IsErr()) {
        return PipelineError(layout.Code());
    }
    pipeline.layout = layout.Value();
#if defined(NOVA_BACKEND_WEBGL2) || defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN)
    const auto sampler = gpu.CreateSampler({});
    if (sampler.IsErr()) {
        return PipelineError(sampler.Code());
    }
    pipeline.sampler = sampler.Value();
#endif
    const auto root = gpu.CreatePipelineLayout({{}, {&pipeline.layout, 1}});
    if (root.IsErr()) {
        return PipelineError(root.Code());
    }
    pipeline.root = root.Value();

    const StringView vs{reinterpret_cast<const char*>(kVertexShader), sizeof(kVertexShader)};
    const StringView ps{reinterpret_cast<const char*>(kFragmentShader), sizeof(kFragmentShader)};
#if defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL)
    constexpr rhi::MetalBindingRemap kFragMetalBindings[] = {
        {0u, 0u, 0u, 2u, 0u},
    };
    rhi::ShaderModuleDesc vertexDesc{};
    vertexDesc.stage = rhi::ShaderStage::Vertex;
    vertexDesc.entryPoint = kVertexEntry;
    vertexDesc.source = vs;
    vertexDesc.payloadDigest = {kVertexShaderDigest, sizeof(kVertexShaderDigest)};
    const auto vertex = gpu.CreateShaderModule(vertexDesc);
    if (vertex.IsErr()) {
        return PipelineError(vertex.Code());
    }
    pipeline.vertex = vertex.Value();

    rhi::ShaderModuleDesc fragmentDesc{};
    fragmentDesc.stage = rhi::ShaderStage::Fragment;
    fragmentDesc.entryPoint = kFragmentEntry;
    fragmentDesc.source = ps;
    fragmentDesc.metalBindings = {kFragMetalBindings, 1};
    fragmentDesc.payloadDigest = {kFragmentShaderDigest, sizeof(kFragmentShaderDigest)};
    const auto fragment = gpu.CreateShaderModule(fragmentDesc);
    if (fragment.IsErr()) {
        return PipelineError(fragment.Code());
    }
    pipeline.fragment = fragment.Value();
#else
    const auto vertex = gpu.CreateShaderModule({{}, rhi::ShaderStage::Vertex, kVertexEntry, vs});
    if (vertex.IsErr()) {
        return PipelineError(vertex.Code());
    }
    pipeline.vertex = vertex.Value();
    const auto fragment = gpu.CreateShaderModule({{}, rhi::ShaderStage::Fragment, kFragmentEntry, ps});
    if (fragment.IsErr()) {
        return PipelineError(fragment.Code());
    }
    pipeline.fragment = fragment.Value();
#endif
    const auto raster = CreateRaster(gpu, pipeline, true);
    if (raster.IsErr()) {
        return PipelineError(raster.Code());
    }
    pipeline.raster = raster.Value();
    return Status::Ok;
}

void ReleasePipeline(rhi::IDevice& gpu, const Pipeline& pipeline) noexcept {
    if (pipeline.raster) {
        (void)gpu.DestroyRenderPipeline(pipeline.raster);
    }
    if (pipeline.fragment) {
        (void)gpu.DestroyShaderModule(pipeline.fragment);
    }
    if (pipeline.vertex) {
        (void)gpu.DestroyShaderModule(pipeline.vertex);
    }
    if (pipeline.root) {
        (void)gpu.DestroyPipelineLayout(pipeline.root);
    }
    if (pipeline.sampler) {
        (void)gpu.DestroySampler(pipeline.sampler);
    }
    if (pipeline.layout) {
        (void)gpu.DestroyBindGroupLayout(pipeline.layout);
    }
}
} // namespace

#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
Status PrepareCopyTarget(Display& display) noexcept {
    auto& gpu = *display.backend.gpu;
    auto& capture = display.backend.capture;
    // Keep partial allocations owned. Retry from the first missing handle
    // without reallocating or losing references on a transient failure.
    if (!capture.copy) {
        const auto raster = CreateRaster(gpu, display.pipeline, false);
        if (raster.IsErr()) {
            return PipelineError(raster.Code());
        }
        capture.copy = raster.Value();
    }
    if (!capture.texture) {
        rhi::TextureDesc desc{};
        desc.format = rhi::Format::RGBA8Unorm;
        desc.extent = {display.surface.width, display.surface.height, 1};
        desc.mipLevels = 1;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
        const auto texture = gpu.CreateTexture(desc);
        if (texture.IsErr()) {
            return PipelineError(texture.Code());
        }
        capture.texture = texture.Value();
    }
    if (!capture.view) {
        const auto view = gpu.CreateTextureView(capture.texture, {});
        if (view.IsErr()) {
            return PipelineError(view.Code());
        }
        capture.view = view.Value();
    }
    if (!capture.group) {
        const rhi::BindGroupEntry entry{0, rhi::BindGroupResource::FromTextureView(capture.view)};
        const auto group = gpu.CreateBindGroup({{}, display.pipeline.layout, {&entry, 1}});
        if (group.IsErr()) {
            return PipelineError(group.Code());
        }
        capture.group = group.Value();
    }
    return Status::Ok;
}

namespace {
Status ReleaseCopyTarget(Backend& backend) noexcept {
    auto& gpu = *backend.gpu;
    auto& capture = backend.capture;
    if (capture.group) {
        if (gpu.DestroyBindGroup(capture.group).IsErr()) {
            return Status::Failed;
        }
        capture.group = {};
    }
    if (capture.view) {
        if (gpu.DestroyTextureView(capture.view).IsErr()) {
            return Status::Failed;
        }
        capture.view = {};
    }
    if (capture.texture) {
        if (gpu.DestroyTexture(capture.texture).IsErr()) {
            return Status::Failed;
        }
        capture.texture = {};
    }
    return Status::Ok;
}
} // namespace
#endif

#if defined(NOVA_GRAPHICS_METAL)
Status ReleaseMetalCapture(Backend& backend) noexcept {
    return ReleaseCopyTarget(backend);
}
#endif

Status CreatePipeline(Display& display) noexcept {
    rhi::IDevice* gpu = display.backend.gpu;
    if (!gpu || gpu->IsLost()) {
        return Status::Unavailable;
    }
    if (gpu->GetBackendType() != kBackend) {
        return Status::Unsupported;
    }
    if (display.pipeline.raster) {
        return Status::Conflict;
    }
    Pipeline candidate{};
    const Status status = BuildPipeline(*gpu, candidate);
    if (status != Status::Ok) {
        ReleasePipeline(*gpu, candidate);
        return status;
    }
    display.pipeline = candidate;
    return Status::Ok;
}

void DestroyPipeline(Display& display) noexcept {
    if (display.backend.gpu) {
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
        (void)ReleaseCopyTarget(display.backend);
        if (display.backend.capture.copy) {
            (void)display.backend.gpu->DestroyRenderPipeline(display.backend.capture.copy);
            display.backend.capture.copy = {};
        }
#endif
        ReleasePipeline(*display.backend.gpu, display.pipeline);
    }
    display.pipeline = {};
}
} // namespace nova::graphics::detail
