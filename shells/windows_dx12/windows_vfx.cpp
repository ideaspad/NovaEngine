#include "windows_vfx.hpp"

namespace nova::runtime2d {

namespace {

// The DXC /Fh output is immutable, embedded in the platform shell.
using BYTE = unsigned char;
#include "live_vfx_cs.inc"
#include "live_vfx_history.inc"
#include "live_vfx_vs.inc"
#include "live_vfx_ps.inc"

struct BurstConstants {
    float velocityX;
    float velocityY;
    float speedLimit;
    float angularVelocity;
    float sizeX;
    float sizeY;
    float age;
    float side;
    uint32_t count;
    uint32_t firstStep;
    uint32_t sourceLife;
    uint32_t targetStep;
    uint32_t hz;
    uint32_t capacity;
    uint32_t pointLife;
    uint32_t resetPage;
    float spacing;
    float width;
    uint32_t keepTail;
    uint32_t padding[45];
};
static_assert(sizeof(BurstConstants) == 256u);

template <typename T>
Span<const uint8_t> Bytes(const T& x) noexcept {
    return {reinterpret_cast<const uint8_t*>(&x), sizeof(x)};
}

template <typename T>
Result<void> Take(Result<T> result, T& output) noexcept {
    if (result.IsErr()) {
        return result.GetError();
    }
    output = result.Value();
    return Result<void>::Success();
}

Error BackendError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView("Win32.VFX"), StringView(message), 0u};
}

} // namespace

LiveVfxBackend WindowsVfxBackend::Bind(rhi::D3D12Device& device) noexcept {
    if (m_device != &device) {
        Shutdown();
        m_device = &device;
    }
    return {this,
            [](void* ctx, const LiveVfxDispatch& req) noexcept {
                return static_cast<WindowsVfxBackend*>(ctx)->Prepare(req);
            },
            [](void* ctx, const LiveVfxDispatch& req) noexcept {
                return static_cast<WindowsVfxBackend*>(ctx)->DispatchDraw(req);
            },
            [](void* ctx, uint64_t id, uint32_t generation) noexcept {
                auto& self = *static_cast<WindowsVfxBackend*>(ctx);
                if (Output* out = self.Find(id, generation)) {
                    self.Release(*out);
                }
            }, true};
}

void WindowsVfxBackend::Shutdown() noexcept {
    if (m_device != nullptr) {
        for (Output& out : m_outputs) {
            Release(out);
        }
        Release(m_graphics);
        m_device = nullptr;
    }
}

void WindowsVfxBackend::Release(Graphics& g) noexcept {
    if (!m_device->IsLost()) {
        if (g.indices.IsValid() && m_device->RetireBuffer(g.indices)) g.indices = {};
        if (g.vertices.IsValid() && m_device->RetireBuffer(g.vertices)) g.vertices = {};
        if (g.pipeline.IsValid() && m_device->RetireRenderPipeline(g.pipeline)) g.pipeline = {};
        if (g.layout.IsValid() && m_device->RetirePipelineLayout(g.layout)) g.layout = {};
        if (g.group.IsValid() && m_device->RetireBindGroupLayout(g.group)) g.group = {};
        if (g.pixel.IsValid() && m_device->RetireShaderModule(g.pixel)) g.pixel = {};
        if (g.vertex.IsValid() && m_device->RetireShaderModule(g.vertex)) g.vertex = {};
        return;
    }
    g = {};
}

void WindowsVfxBackend::Release(Output& out) noexcept {
    if (!m_device->IsLost()) {
        if (out.texture.IsValid() && m_device->RetireOffscreenTexture(out.texture, out.view)) {
            out.texture = {};
            out.view = {};
        }
        if (out.positions.IsValid() && m_device->RetireBuffer(out.positions)) out.positions = {};
        if (out.committed.IsValid() && m_device->RetireBuffer(out.committed)) out.committed = {};
        if (out.candidate.IsValid() && m_device->RetireBuffer(out.candidate)) out.candidate = {};
        if (out.params.IsValid() && m_device->RetireBuffer(out.params)) out.params = {};
        if (out.texture || out.view || out.positions || out.committed || out.candidate || out.params) return;
    }
    out = {};
}

Result<void> WindowsVfxBackend::Build(Graphics& next) noexcept {
    using namespace rhi;
    ShaderModuleDesc shader{};
    shader.stage = ShaderStage::Vertex;
    shader.entryPoint = StringView("position");
    shader.source = StringView(reinterpret_cast<const char*>(kLiveVfx_vs), sizeof(kLiveVfx_vs));
    auto rc = Take(m_device->CreateShaderModule(shader), next.vertex);
    if (rc.IsErr()) return rc;
    shader.stage = ShaderStage::Fragment;
    shader.entryPoint = StringView("shade");
    shader.source = StringView(reinterpret_cast<const char*>(kLiveVfx_ps), sizeof(kLiveVfx_ps));
    rc = Take(m_device->CreateShaderModule(shader), next.pixel);
    if (rc.IsErr()) return rc;

    const BindingLayoutEntry storage{0u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u};
    rc = Take(m_device->CreateBindGroupLayout({"burst group", 0u, {&storage, 1u}}), next.group);
    if (rc.IsErr()) return rc;
    rc = Take(m_device->CreatePipelineLayout({"burst layout", {&next.group, 1u}}), next.layout);
    if (rc.IsErr()) return rc;
    const VertexBufferLayout layout{0u, 8u, false};
    const VertexAttribute attr{0u, 0u, VertexFormat::Float32x2, 0u};
    const ColorTargetState color{Format::RGBA8Unorm};
    RenderPipelineDesc pipeline{};
    pipeline.layout = next.layout;
    pipeline.vertexShader = next.vertex;
    pipeline.fragmentShader = next.pixel;
    pipeline.vertexLayout = {{&layout, 1u}, {&attr, 1u}};
    pipeline.primitive.cullMode = CullMode::None;
    pipeline.colorTargets = {&color, 1u};
    rc = Take(m_device->CreateRenderPipeline(pipeline), next.pipeline);
    if (rc.IsErr()) return rc;

    const float quad[] = {0, 0, 1, 0, 0, 1, 1, 1};
    const uint16_t indices[] = {0, 1, 2, 2, 1, 3};
    rc = Take(m_device->CreateBuffer({"burst vertices", BufferUsage::Vertex | BufferUsage::CopyDst,
                                      MemoryType::CPUToGPU, sizeof(quad)}), next.vertices);
    if (rc.IsErr()) return rc;
    rc = Take(m_device->CreateBuffer({"burst indices", BufferUsage::Index | BufferUsage::CopyDst,
                                      MemoryType::CPUToGPU, sizeof(indices)}), next.indices);
    if (rc.IsErr()) return rc;
    rc = m_device->WriteBuffer(next.vertices, 0u, Bytes(quad));
    if (rc.IsErr()) return rc;
    return m_device->WriteBuffer(next.indices, 0u, Bytes(indices));
}

WindowsVfxBackend::Output* WindowsVfxBackend::Find(uint64_t id, uint32_t generation) noexcept {
    for (Output& out : m_outputs) {
        if (out.instanceId == id && out.playGeneration == generation) return &out;
    }
    return nullptr;
}

Result<void> WindowsVfxBackend::Prepare(const LiveVfxDispatch& req) noexcept {
    using namespace rhi;
    if (m_device == nullptr || m_device->IsLost() || req.instanceId == 0u || req.playGeneration == 0u ||
        req.textureSide == 0u || req.textureSide > 1024u || req.particleCount == 0u || req.particleCount > 4096u ||
        req.stepHz == 0u || req.lifetimeSteps == 0u || req.step >= req.EndStep() ||
        (req.IsTimed() && (req.particleCount != 1u || req.EndStep() > 4096u)) ||
        (req.historyCapacity && (req.historyCapacity < 2u || req.historyCapacity > 256u ||
                                 req.historyLifetimeSteps == 0u || req.historyLifetimeSteps > 4096u ||
                                 !(req.historyWidth > 0.f) || !(req.historySpacing > 0.f))) ||
        Find(req.instanceId, req.playGeneration) != nullptr) {
        return BackendError(ErrorCode::InvalidState, "invalid device or burst");
    }
    Output* available = Find(0u, 0u);
    if (available == nullptr) {
        return BackendError(ErrorCode::OutOfCapacity, "burst targets exhausted");
    }
    if (!m_graphics.pipeline.IsValid()) {
        Graphics next{};
        const auto built = Build(next);
        if (built.IsErr()) {
            Release(next);
            return built;
        }
        m_graphics = next;
    }
    Output next{};
    next.historyCapacity = req.historyCapacity;
    const uint32_t drawCount = req.historyCapacity ? req.historyCapacity - 1u : req.particleCount;
    auto rc = Take(m_device->CreateBuffer({"burst params", BufferUsage::Uniform | BufferUsage::CopyDst,
                                           MemoryType::CPUToGPU, sizeof(BurstConstants)}), next.params);
    if (rc.IsOk()) {
        rc = Take(m_device->CreateBuffer({"burst state", BufferUsage::Storage,
                                          MemoryType::GPUOnly, drawCount * 32u}), next.positions);
    }
    if (rc.IsOk() && req.historyCapacity) {
        const uint32_t bytes = (req.historyCapacity + 1u) * 16u;
        BufferUsage usage = BufferUsage::Storage;
#if defined(NOVA_TEST_LIVE_VFX)
        usage = usage | BufferUsage::CopySrc;
#endif
        rc = Take(m_device->CreateBuffer({"trail A", usage, MemoryType::GPUOnly, bytes}), next.committed);
        if (rc.IsOk()) {
            rc = Take(m_device->CreateBuffer({"trail B", usage, MemoryType::GPUOnly, bytes}), next.candidate);
        }
    }
    if (rc.IsOk()) {
        TextureDesc rt{};
        rt.format = Format::RGBA8Unorm;
        rt.extent = {req.textureSide, req.textureSide, 1u};
        rt.mipLevels = 1u;
        rt.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
        rt.hasOptimizedClearColor = true;
        rt.optimizedClearColor = {0, 0, 0, 0};
        rc = Take(m_device->CreateTexture(rt), next.texture);
    }
    if (rc.IsOk()) rc = Take(m_device->CreateTextureView(next.texture, {}), next.view);
    if (rc.IsErr()) {
        Release(next);
        return rc;
    }
    next.instanceId = req.instanceId;
    next.playGeneration = req.playGeneration;
    next.deviceGeneration = req.deviceGeneration;
    next.count = req.particleCount;
    next.side = req.textureSide;
    *available = next;
    return Result<void>::Success();
}

Result<LiveVfxImage> WindowsVfxBackend::DispatchDraw(const LiveVfxDispatch& req) noexcept {
    using namespace rhi;
    Output* out = Find(req.instanceId, req.playGeneration);
    if (m_device == nullptr || m_device->IsLost() || out == nullptr || out->deviceGeneration != req.deviceGeneration ||
        req.particleCount != out->count || req.textureSide != out->side || req.stepHz == 0u ||
        req.historyCapacity != out->historyCapacity || req.step >= req.EndStep() ||
        (out->lastStep != UINT64_MAX && req.step < out->lastStep)) {
        return BackendError(ErrorCode::InvalidState, "stale burst");
    }
    const bool history = req.historyCapacity != 0u;
    const uint32_t drawCount = history ? req.historyCapacity - 1u : out->count;
    const uint32_t historyBytes = (req.historyCapacity + 1u) * 16u;
    const uint32_t step = static_cast<uint32_t>(req.step);
    const BurstConstants params{req.velocityX, req.velocityY, req.speedLimit, req.angularVelocity, req.sizeX, req.sizeY,
                                step > req.firstStep ? static_cast<float>(step - req.firstStep) / req.stepHz : 0.0f,
                                static_cast<float>(out->side), out->count, req.firstStep, req.lifetimeSteps, step,
                                req.stepHz, req.historyCapacity, req.historyLifetimeSteps,
                                out->lastStep == UINT64_MAX ? 1u : 0u, req.historySpacing,
                                req.historyWidth, req.keepTail ? 1u : 0u, {}};
    auto rc = m_device->WriteBuffer(out->params, 0u, Bytes(params));
    if (rc.IsErr()) return rc.GetError();
    using Kind = D3D12ComputeBinding::Kind;
    const D3D12ComputeBinding inputs[] = {
        {Kind::Cbv, 0u, 0u, out->params, 0u, sizeof(BurstConstants), 0u},
        {Kind::RawUav, 0u, 0u, out->positions, 0u, drawCount * 32u, 0u},
        {Kind::RawSrv, 0u, 0u, out->committed, 0u, historyBytes, 0u},
        {Kind::RawUav, 1u, 0u, out->candidate, 0u, historyBytes, 0u},
    };
    D3D12ComputePassDesc pass{{kLiveVfx_cs, sizeof(kLiveVfx_cs)}, {inputs, 2u},
                               (out->count + 63u) / 64u, 1u, 1u, true};
    if (history) {
        pass.dxilBytecode = {kLiveVfx_history, sizeof(kLiveVfx_history)};
        pass.bindings = {inputs, 4u};
    }
    rc = m_device->ExecuteComputePasses({&pass, 1u});
    if (rc.IsErr()) return rc.GetError();
#if defined(NOVA_TEST_LIVE_VFX)
    if (m_failAfterCompute) return BackendError(ErrorCode::InvalidState, "injected pre-draw failure");
#endif
    const D3D12ComputeBinding state{Kind::RawSrv, 0u, 0u, out->positions, 0u, drawCount * 32u, 0u};
    D3D12IndirectDrawDesc draw{};
    draw.pipeline = m_graphics.pipeline;
    draw.colorTarget = out->view;
    draw.targetWidth = out->side;
    draw.targetHeight = out->side;
    draw.vertexBuffer = m_graphics.vertices;
    draw.vertexStride = 8u;
    draw.indexBuffer = m_graphics.indices;
    draw.graphicsBindings = {&state, 1u};
    draw.useDirectDrawInstead = true;
    draw.directIndexCount = 6u;
    draw.directInstanceCount = drawCount;
    draw.transparentClear = true;
    rc = m_device->ExecuteSingleIndirectOrDirectDraw(draw);
    if (rc.IsErr()) return rc.GetError();
    if (history) {
        const BufferHandle previous = out->committed;
        out->committed = out->candidate;
        out->candidate = previous;
    }
    out->lastStep = req.step;
#if defined(NOVA_TEST_LIVE_VFX)
    m_observed = req;
#endif
    return Result<LiveVfxImage>::Success(
        LiveVfxImage{out->texture, 1u, 1u, req.instanceId, req.step, req.deviceGeneration, req.playGeneration});
}

} // namespace nova::runtime2d
