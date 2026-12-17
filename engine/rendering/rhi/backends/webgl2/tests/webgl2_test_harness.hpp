#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "rhi.hpp"
#include "webgl2_device.hpp"

namespace nova::rhi::webgl2::test {

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
    }
    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            printf("FAIL %s: %s (%s:%d)\n", currentCase, expression, file, line);
        }
    }
    void EndCase() noexcept {
        ++cases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL", currentCase,
               static_cast<unsigned long long>(caseChecks));
    }
};

class TestAllocator final : public IAllocator {
public:
    TestAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~TestAllocator() override = default;
    TestAllocator(const TestAllocator&) = delete;
    TestAllocator& operator=(const TestAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (!IsValidAlignment(alignment)) {
            ++m_failures;
            return nullptr;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        size_t total = 0;
        if (!CheckAddSize(sizeof(Header), effective - 1, total) || !CheckAddSize(total, sizeBytes, total)) {
            ++m_failures;
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            ++m_failures;
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(Header);
        const uintptr_t aligned = (start + (effective - 1)) & ~(static_cast<uintptr_t>(effective) - 1);
        Header header;
        header.magic = kMagic;
        header.owner = m_instanceId;
        header.size = sizeBytes;
        header.alignment = alignment;
        header.base = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        ++m_activeBlocks;
        m_activeBytes += sizeBytes;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            return false;
        }
        Header header;
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(Header)),
               sizeof(Header));
        if (header.magic != kMagic || header.owner != m_instanceId || header.size != sizeBytes ||
            header.alignment != alignment) {
            return false;
        }
        free(header.base);
        --m_activeBlocks;
        m_activeBytes -= sizeBytes;
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static constexpr uint64_t kMagic = UINT64_C(0x574542474C325445);

    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_failures = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
};

[[nodiscard]] inline bool ContainsText(StringView haystack, const char* needle) noexcept {
    if (haystack.Data() == nullptr || needle == nullptr) {
        return false;
    }
    const size_t needleLength = strlen(needle);
    if (needleLength == 0) {
        return true;
    }
    if (haystack.Size() < needleLength) {
        return false;
    }
    for (size_t i = 0; i + needleLength <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, needleLength) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline bool PixelMatches(const u8* rgba, size_t pixelIndex, u8 r, u8 g, u8 b, u8 a,
                                       int tolerance = 1) noexcept {
    const u8* pixel = rgba + pixelIndex * 4u;
    const int dr = static_cast<int>(pixel[0]) - static_cast<int>(r);
    const int dg = static_cast<int>(pixel[1]) - static_cast<int>(g);
    const int db = static_cast<int>(pixel[2]) - static_cast<int>(b);
    const int da = static_cast<int>(pixel[3]) - static_cast<int>(a);
    return dr >= -tolerance && dr <= tolerance && dg >= -tolerance && dg <= tolerance &&
           db >= -tolerance && db <= tolerance && da >= -tolerance && da <= tolerance;
}

inline void PrintPixel(const char* tag, const u8* rgba, size_t pixelIndex) noexcept {
    const u8* pixel = rgba + pixelIndex * 4u;
    printf("%s=(%u,%u,%u,%u)\n", tag, static_cast<unsigned>(pixel[0]), static_cast<unsigned>(pixel[1]),
           static_cast<unsigned>(pixel[2]), static_cast<unsigned>(pixel[3]));
}

[[nodiscard]] inline BufferDesc VertexBufferDesc(u64 sizeBytes, BufferUsage extra = BufferUsage::None) noexcept {
    BufferDesc desc;
    desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst | extra;
    desc.memory = MemoryType::Auto;
    desc.size = sizeBytes;
    return desc;
}

[[nodiscard]] inline TextureDesc Texture2DDesc(u32 width, u32 height, Format format = Format::RGBA8Unorm,
                                               TextureUsage usage = TextureUsage::ColorAttachment |
                                                                    TextureUsage::Sampled |
                                                                    TextureUsage::CopySrc |
                                                                    TextureUsage::CopyDst) noexcept {
    TextureDesc desc;
    desc.dimension = TextureDimension::Dim2D;
    desc.format = format;
    desc.extent.width = width;
    desc.extent.height = height;
    desc.extent.depth = 1;
    desc.mipLevels = 1;
    desc.arrayLayers = 1;
    desc.sampleCount = 1;
    desc.usage = usage;
    return desc;
}

[[nodiscard]] inline TextureViewDesc DefaultViewDesc(TextureAspect aspect = TextureAspect::Color) noexcept {
    TextureViewDesc desc;
    desc.viewType = TextureViewType::Default;
    desc.range.aspect = aspect;
    desc.range.baseMipLevel = 0;
    desc.range.mipLevelCount = 1;
    desc.range.baseArrayLayer = 0;
    desc.range.layerCount = 1;
    return desc;
}

[[nodiscard]] inline ShaderModuleDesc MakeShaderDesc(ShaderStage stage, StringView source) noexcept {
    ShaderModuleDesc desc;
    desc.label = StringView(stage == ShaderStage::Vertex ? "vs" : "fs");
    desc.stage = stage;
    desc.entryPoint = StringView("main");
    desc.source = source;
    return desc;
}

[[nodiscard]] inline Result<void> FinishAndSubmit(WebGL2Device& device, CommandEncoder& encoder) noexcept {
    Result<CommandBuffer> finished = encoder.Finish();
    if (finished.IsErr()) {
        return Result<void>::Failure(finished.GetError());
    }
    Result<SubmissionToken> submitted = device.Submit(finished.Value());
    if (submitted.IsErr()) {
        return Result<void>::Failure(submitted.GetError());
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<CommandEncoder> MakeEncoder(WebGL2Device& device, AllocatorContext allocator,
                                                       const char* label = "enc") noexcept {
    CommandEncoder encoder;
    CommandEncoderDescriptor desc;
    desc.label = StringView(label);
    const Result<void> init = encoder.Initialize(device, allocator, desc);
    if (init.IsErr()) {
        return Result<CommandEncoder>::Failure(init.GetError());
    }
    return Result<CommandEncoder>::Success(static_cast<CommandEncoder&&>(encoder));
}

inline constexpr char kSolidVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
out vec4 vColor;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vColor = aColor;
}
)GLSL";

inline constexpr char kSolidFS[] = R"GLSL(#version 300 es
precision highp float;
in vec4 vColor;
out vec4 color;
void main() { color = vColor; }
)GLSL";

inline constexpr char kFullPosVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
void main() { gl_Position = vec4(aPos, 0.0, 1.0); }
)GLSL";

inline constexpr char kFullUVVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vUV = aUV;
}
)GLSL";

inline constexpr char kTexturedR8FS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
out vec4 color;
uniform sampler2D uTex0;
void main() { color = vec4(texture(uTex0, vUV).r, 0.5, 0.5, 1.0); }
)GLSL";

inline constexpr char kTexturedColorFS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
out vec4 color;
uniform sampler2D uTex0;
void main() { color = texture(uTex0, vUV); }
)GLSL";

inline constexpr char kTwoTextureFS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
out vec4 color;
uniform sampler2D uTex0;
uniform sampler2D uTex1;
void main() {
    float r = texture(uTex0, vUV).r;
    float g = texture(uTex1, vUV).g;
    color = vec4(r, g, 0.0, 1.0);
}
)GLSL";

inline constexpr char kRedFS[] = R"GLSL(#version 300 es
precision highp float;
out vec4 color;
void main() { color = vec4(1.0, 0.0, 0.0, 1.0); }
)GLSL";

inline constexpr char kGreenFS[] = R"GLSL(#version 300 es
precision highp float;
out vec4 color;
void main() { color = vec4(0.0, 1.0, 0.0, 1.0); }
)GLSL";

inline constexpr char kBlueFS[] = R"GLSL(#version 300 es
precision highp float;
out vec4 color;
void main() { color = vec4(0.0, 0.0, 1.0, 1.0); }
)GLSL";

inline constexpr char kWhiteFS[] = R"GLSL(#version 300 es
precision highp float;
out vec4 color;
void main() { color = vec4(1.0, 1.0, 1.0, 1.0); }
)GLSL";

inline constexpr char kQuadrantFS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
out vec4 color;
void main() {
    if (vUV.y >= 0.5) {
        color = vUV.x < 0.5 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);
    } else {
        color = vUV.x < 0.5 ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 1.0, 0.0, 1.0);
    }
}
)GLSL";

inline constexpr char kUboFS[] = R"GLSL(#version 300 es
precision highp float;
layout(std140) uniform Frame {
    mat4 M;
    vec4 tint[2];
};
out vec4 color;
void main() {
    vec4 p = vec4(1.0, 2.0, 0.5, 1.0);
    vec4 r = M * p + tint[1];
    color = vec4(r.x / 8.0, r.y / 8.0, r.z, r.w);
}
)GLSL";

inline constexpr char kInstancedVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aOffset;
out vec3 vColor;
void main() {
    gl_Position = vec4(aPos * 0.5 + aOffset, 0.0, 1.0);
    vColor = vec3(aOffset.x + 0.5, 0.5, 0.5);
}
)GLSL";

inline constexpr char kInstancedFS[] = R"GLSL(#version 300 es
precision mediump float;
in vec3 vColor;
out vec4 color;
void main() { color = vec4(vColor, 1.0); }
)GLSL";

inline constexpr char kColorZVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in float aDepth;
out vec4 vColor;
void main() {
    gl_Position = vec4(aPos, aDepth * 2.0 - 1.0, 1.0);
    vColor = aColor;
}
)GLSL";

inline constexpr char kBadSyntaxVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
void main() {
    gl_Position = vec4(aPos, 0.0, missingSymbol);
}
)GLSL";

inline constexpr char kLinkBadVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
out vec4 vColor;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vColor = vec4(1.0, 0.0, 0.0, 1.0);
}
)GLSL";

inline constexpr char kLinkBadFS[] = R"GLSL(#version 300 es
precision highp float;
in vec3 vColor;
out vec4 color;
void main() { color = vec4(vColor, 1.0); }
)GLSL";

[[nodiscard]] inline ColorTargetState MakeColorTarget(Format format = Format::RGBA8Unorm,
                                                       bool blendEnabled = false,
                                                       BlendFactor src = BlendFactor::One,
                                                       BlendFactor dst = BlendFactor::Zero,
                                                       BlendOp op = BlendOp::Add,
                                                       u8 writeMask = 0x0Fu,
                                                       BlendFactor alphaSrc = BlendFactor::One,
                                                       BlendFactor alphaDst = BlendFactor::Zero) noexcept {
    ColorTargetState target;
    target.format = format;
    target.writeMask = writeMask;
    target.blend.enabled = blendEnabled;
    target.blend.color.srcFactor = src;
    target.blend.color.dstFactor = dst;
    target.blend.color.operation = op;
    target.blend.alpha.srcFactor = alphaSrc;
    target.blend.alpha.dstFactor = alphaDst;
    target.blend.alpha.operation = op;
    return target;
}

[[nodiscard]] inline Result<BindGroupLayoutHandle> MakeLayout(WebGL2Device& device, u32 group,
                                                              const BindingLayoutEntry* entries,
                                                              size_t entryCount) noexcept {
    BindGroupLayoutDesc desc;
    desc.label = StringView("layout");
    desc.group = group;
    desc.entries = Span<const BindingLayoutEntry>(entries, entryCount);
    return device.CreateBindGroupLayout(desc);
}

[[nodiscard]] inline Result<PipelineLayoutHandle> MakePipelineLayout(WebGL2Device& device,
                                                                     const BindGroupLayoutHandle* layouts,
                                                                     size_t layoutCount) noexcept {
    PipelineLayoutDesc desc;
    desc.label = StringView("pipeline_layout");
    desc.layouts = Span<const BindGroupLayoutHandle>(layouts, layoutCount);
    return device.CreatePipelineLayout(desc);
}

[[nodiscard]] inline Result<BindGroupHandle> MakeBindGroup(WebGL2Device& device, BindGroupLayoutHandle layout,
                                                           const BindGroupEntry* entries,
                                                           size_t entryCount) noexcept {
    BindGroupDesc desc;
    desc.label = StringView("bind_group");
    desc.layout = layout;
    desc.entries = Span<const BindGroupEntry>(entries, entryCount);
    return device.CreateBindGroup(desc);
}

[[nodiscard]] inline Result<RenderPipelineHandle> MakePipeline(
        WebGL2Device& device, PipelineLayoutHandle layout, const char* vertexSource, const char* fragmentSource,
        const VertexBufferLayout* buffers, size_t bufferCount, const VertexAttribute* attributes,
        size_t attributeCount, const ColorTargetState* colors, size_t colorCount,
        Format depthFormat = Format::Undefined, CompareOp depthCompare = CompareOp::Always,
        bool depthWrite = false, CullMode cullMode = CullMode::None,
        PrimitiveTopology topology = PrimitiveTopology::TriangleStrip) noexcept {
    ShaderModuleDesc vertexDesc = MakeShaderDesc(ShaderStage::Vertex, StringView(vertexSource));
    Result<ShaderModuleHandle> vertexShader = device.CreateShaderModule(vertexDesc);
    if (vertexShader.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(vertexShader.GetError());
    }
    ShaderModuleDesc fragmentDesc = MakeShaderDesc(ShaderStage::Fragment, StringView(fragmentSource));
    Result<ShaderModuleHandle> fragmentShader = device.CreateShaderModule(fragmentDesc);
    if (fragmentShader.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(fragmentShader.GetError());
    }
    RenderPipelineDesc desc;
    desc.label = StringView("test_pipeline");
    desc.layout = layout;
    desc.vertexShader = vertexShader.Value();
    desc.fragmentShader = fragmentShader.Value();
    desc.vertexLayout.buffers = Span<const VertexBufferLayout>(buffers, bufferCount);
    desc.vertexLayout.attributes = Span<const VertexAttribute>(attributes, attributeCount);
    desc.primitive.topology = topology;
    desc.primitive.cullMode = cullMode;
    desc.primitive.frontFace = FrontFace::CounterClockwise;
    desc.depthStencil.format = depthFormat;
    desc.depthStencil.depthWriteEnabled = depthWrite;
    desc.depthStencil.depthCompare = depthCompare;
    desc.colorTargets = Span<const ColorTargetState>(colors, colorCount);
    desc.sampleCount = 1;
    return device.CreateRenderPipeline(desc);
}

[[nodiscard]] inline Result<CommandEncoder> BeginColorPass(WebGL2Device& device, AllocatorContext allocator,
                                                          TextureViewHandle colorView, u32 width, u32 height,
                                                          ColorF clearColor, TextureViewHandle depthView = {},
                                                          float depthClear = 1.0f,
                                                          bool clearDepth = false) noexcept {
    Result<CommandEncoder> encoderResult = MakeEncoder(device, allocator);
    if (encoderResult.IsErr()) {
        return encoderResult;
    }
    CommandEncoder encoder = static_cast<CommandEncoder&&>(encoderResult.Value());
    RenderPassColorAttachment colorAttachment;
    colorAttachment.view = colorView;
    colorAttachment.loadOp = LoadOp::Clear;
    colorAttachment.storeOp = StoreOp::Store;
    colorAttachment.clearValue = clearColor;
    RenderPassDepthStencilAttachment depthAttachment;
    depthAttachment.view = depthView;
    depthAttachment.depthLoadOp = clearDepth ? LoadOp::Clear : LoadOp::Load;
    depthAttachment.depthStoreOp = StoreOp::Store;
    depthAttachment.depthClearValue = depthClear;
    RenderPassDesc pass;
    pass.label = StringView("pass");
    pass.colorAttachments = Span<const RenderPassColorAttachment>(&colorAttachment, 1);
    pass.depthStencil = depthView.IsValid() ? &depthAttachment : nullptr;
    const Result<void> begun = encoder.BeginRenderPass(pass);
    if (begun.IsErr()) {
        return Result<CommandEncoder>::Failure(begun.GetError());
    }
    (void)width;
    (void)height;
    return Result<CommandEncoder>::Success(static_cast<CommandEncoder&&>(encoder));
}

[[nodiscard]] inline Result<void> DrawFullscreenAndSubmit(
        WebGL2Device& device, AllocatorContext allocator, RenderPipelineHandle pipeline,
        BindGroupHandle bindGroup, bool hasBindGroup, BufferHandle vertexBuffer, u32 vertexCount,
        u32 instanceCount, TextureViewHandle colorView, u32 width, u32 height, ColorF clearColor,
        TextureViewHandle depthView = {}, float depthClear = 1.0f, bool clearDepth = false,
        const Rect2D* scissor = nullptr, u32 firstVertex = 0) noexcept {
    Result<CommandEncoder> encoderResult =
            BeginColorPass(device, allocator, colorView, width, height, clearColor, depthView, depthClear, clearDepth);
    if (encoderResult.IsErr()) {
        return Result<void>::Failure(encoderResult.GetError());
    }
    CommandEncoder encoder = static_cast<CommandEncoder&&>(encoderResult.Value());
    Result<void> step = encoder.SetPipeline(pipeline);
    if (step.IsErr()) {
        return step;
    }
    if (hasBindGroup) {
        step = encoder.SetBindGroup(0, bindGroup);
        if (step.IsErr()) {
            return step;
        }
    }
    step = encoder.SetVertexBuffer(0, vertexBuffer, 0);
    if (step.IsErr()) {
        return step;
    }
    ViewportRect viewport;
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(width);
    viewport.height = static_cast<float>(height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    step = encoder.SetViewport(viewport);
    if (step.IsErr()) {
        return step;
    }
    Rect2D fullScissor;
    fullScissor.x = 0;
    fullScissor.y = 0;
    fullScissor.width = width;
    fullScissor.height = height;
    step = encoder.SetScissor(scissor != nullptr ? *scissor : fullScissor);
    if (step.IsErr()) {
        return step;
    }
    step = encoder.Draw(vertexCount, instanceCount, firstVertex, 0);
    if (step.IsErr()) {
        return step;
    }
    step = encoder.EndRenderPass();
    if (step.IsErr()) {
        return step;
    }
    return FinishAndSubmit(device, encoder);
}

} // namespace nova::rhi::webgl2::test

#define NOVA_GL_CHECK(context, ...) \
    (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
