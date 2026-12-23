#include "conformance_common.hpp"
#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "webgl2_device.hpp"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::conformance;
using namespace nova::rhi::webgl2;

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

inline constexpr char kDepthVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in float aDepth;
out vec4 vColor;
void main() {
    gl_Position = vec4(aPos, aDepth * 2.0 - 1.0, 1.0);
    vColor = aColor;
}
)GLSL";

inline constexpr char kQuadrantVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vUV = aUV;
}
)GLSL";

inline constexpr char kQuadrantFS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
out vec4 color;
void main() {
    if (vUV.y < 0.5) {
        color = vUV.x < 0.5 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);
    } else {
        color = vUV.x < 0.5 ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 1.0, 0.0, 1.0);
    }
}
)GLSL";

inline constexpr char kTexturedVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    // WebGL textures use bottom-left UV origin; flip once to sample top-left data.
    vUV = vec2(aUV.x, 1.0 - aUV.y);
}
)GLSL";

inline constexpr char kTexturedFS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
out vec4 color;
uniform sampler2D uTex0;
void main() { color = texture(uTex0, vUV); }
)GLSL";

const float kQuadUv[16] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f,
};

const float kSolidQuad[24] = {
        -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f,
        -1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
};

const float kBlendQuad[24] = {
        -1.0f, -1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
         1.0f, -1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
        -1.0f,  1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
         1.0f,  1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
};

const float kNearQuad[28] = {
        -0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.25f,
         0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.25f,
        -0.5f,  0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.25f,
         0.5f,  0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.25f,
};

const float kFarQuad[28] = {
        -1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.75f,
         1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.75f,
        -1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.75f,
         1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.75f,
};

static constexpr u32 kArtifactCount = 5;
static u8 g_artifacts[kArtifactCount][kImageBytes];
static u32 g_artifactValid[kArtifactCount] = {};
static u8 g_sceneA[kImageBytes];
static u8 g_sceneB[kImageBytes];
static u8 g_sceneC[kImageBytes];
static u8 g_recoveryPost[kImageBytes];
static u8 g_reference[kImageBytes];
static u32 g_failures = 0;
static bool g_phase1Lost = false;

// Handles kept alive across the real WEBGL_lose_context loss/restore.
static BufferHandle g_oldBuffer{};
static TextureHandle g_oldTexture{};
static TextureViewHandle g_oldView{};
static SamplerHandle g_oldSampler{};
static BindGroupLayoutHandle g_oldLayout{};
static BindGroupHandle g_oldBindGroup{};
static ShaderModuleHandle g_oldShader{};
static RenderPipelineHandle g_oldPipeline{};
static PipelineLayoutHandle g_oldPipelineLayout{};
static CommandBuffer g_oldCommand;

void PrintError(const char* tag, const Error& error) noexcept {
    const char* message = error.message.Data() != nullptr ? error.message.Data() : "";
    printf("ERR %s code=%u position=%u message=%.*s\n", tag, static_cast<unsigned>(error.code),
           static_cast<unsigned>(error.position), static_cast<int>(error.message.Size()), message);
}

void Check(bool condition, const char* message) noexcept {
    if (!condition) {
        ++g_failures;
        printf("FAIL %s\n", message);
    }
}

bool CreateWebGLShaper(WebGL2Device& device, const char* source, ShaderStage stage,
                       ShaderModuleHandle& outHandle) noexcept {
    ShaderModuleDesc desc;
    desc.label = StringView("conformance_shader");
    desc.stage = stage;
    desc.entryPoint = StringView("main");
    desc.source = StringView(source);
    Result<ShaderModuleHandle> shader = device.CreateShaderModule(desc);
    if (shader.IsErr()) {
        PrintError("CreateShaderModule", shader.GetError());
        return false;
    }
    outHandle = shader.Value();
    return true;
}

struct WebGL2SceneAssets {
    ShaderModuleHandle solidVs{};
    ShaderModuleHandle solidFs{};
    ShaderModuleHandle depthVs{};
    ShaderModuleHandle quadrantVs{};
    ShaderModuleHandle quadrantFs{};
    ShaderModuleHandle texturedVs{};
    ShaderModuleHandle texturedFs{};
    BindGroupLayoutHandle texturedLayout{};
    PipelineLayoutHandle emptyLayout{};
    PipelineLayoutHandle texturedPipelineLayout{};
    RenderPipelineHandle solidPipeline{};
    RenderPipelineHandle blendPipeline{};
    RenderPipelineHandle depthPipeline{};
    RenderPipelineHandle quadrantPipeline{};
    RenderPipelineHandle texturedPipeline{};

    bool Create(WebGL2Device& device) noexcept {
        bool ok = CreateWebGLShaper(device, kSolidVS, ShaderStage::Vertex, solidVs) &&
                  CreateWebGLShaper(device, kSolidFS, ShaderStage::Fragment, solidFs) &&
                  CreateWebGLShaper(device, kDepthVS, ShaderStage::Vertex, depthVs) &&
                  CreateWebGLShaper(device, kQuadrantVS, ShaderStage::Vertex, quadrantVs) &&
                  CreateWebGLShaper(device, kQuadrantFS, ShaderStage::Fragment, quadrantFs) &&
                  CreateWebGLShaper(device, kTexturedVS, ShaderStage::Vertex, texturedVs) &&
                  CreateWebGLShaper(device, kTexturedFS, ShaderStage::Fragment, texturedFs);
        if (!ok) {
            return false;
        }
        Result<PipelineLayoutHandle> empty = CreateEmptyPipelineLayout(device);
        if (empty.IsErr()) {
            PrintError("emptyLayout", empty.GetError());
            return false;
        }
        emptyLayout = empty.Value();
        BindingLayoutEntry entries[2] = {
                {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {1, BindingType::Sampler, ShaderStage::Fragment, 1},
        };
        BindGroupLayoutDesc layoutDesc;
        layoutDesc.label = StringView("textured_layout");
        layoutDesc.group = 0;
        layoutDesc.entries = Span<const BindingLayoutEntry>(entries, 2);
        Result<BindGroupLayoutHandle> layout = device.CreateBindGroupLayout(layoutDesc);
        if (layout.IsErr()) {
            PrintError("texturedLayout", layout.GetError());
            return false;
        }
        texturedLayout = layout.Value();
        PipelineLayoutDesc pipelineLayoutDesc;
        pipelineLayoutDesc.label = StringView("textured_pipeline_layout");
        pipelineLayoutDesc.layouts = Span<const BindGroupLayoutHandle>(&texturedLayout, 1);
        Result<PipelineLayoutHandle> pipelineLayout = device.CreatePipelineLayout(pipelineLayoutDesc);
        if (pipelineLayout.IsErr()) {
            PrintError("texturedPipelineLayout", pipelineLayout.GetError());
            return false;
        }
        texturedPipelineLayout = pipelineLayout.Value();
        VertexBufferLayout solidBuffer{0, 24, false};
        VertexAttribute solidAttributes[2] = {
                {0, 0, VertexFormat::Float32x2, 0},
                {1, 0, VertexFormat::Float32x4, 8},
        };
        ColorTargetState rgbaTarget = MakeColorTarget(Format::RGBA8Unorm, false);
        ColorTargetState blendTarget = MakeColorTarget(Format::RGBA8Unorm, true);
        Result<RenderPipelineHandle> solid = CreatePipelineSimple(
                device, emptyLayout, solidVs, solidFs, &solidBuffer, 1, solidAttributes, 2, &rgbaTarget, 1);
        if (solid.IsErr()) {
            PrintError("solidPipeline", solid.GetError());
            return false;
        }
        solidPipeline = solid.Value();
        Result<RenderPipelineHandle> blend = CreatePipelineSimple(
                device, emptyLayout, solidVs, solidFs, &solidBuffer, 1, solidAttributes, 2, &blendTarget, 1);
        if (blend.IsErr()) {
            PrintError("blendPipeline", blend.GetError());
            return false;
        }
        blendPipeline = blend.Value();
        VertexBufferLayout depthBuffer{0, 28, false};
        VertexAttribute depthAttributes[3] = {
                {0, 0, VertexFormat::Float32x2, 0},
                {1, 0, VertexFormat::Float32x4, 8},
                {2, 0, VertexFormat::Float32, 24},
        };
        Result<RenderPipelineHandle> depth = CreatePipelineSimple(
                device, emptyLayout, depthVs, solidFs, &depthBuffer, 1, depthAttributes, 3, &rgbaTarget, 1,
                Format::D32Float, CompareOp::Less, true);
        if (depth.IsErr()) {
            PrintError("depthPipeline", depth.GetError());
            return false;
        }
        depthPipeline = depth.Value();
        VertexBufferLayout uvBuffer{0, 16, false};
        VertexAttribute uvAttributes[2] = {
                {0, 0, VertexFormat::Float32x2, 0},
                {1, 0, VertexFormat::Float32x2, 8},
        };
        Result<RenderPipelineHandle> quadrant = CreatePipelineSimple(
                device, emptyLayout, quadrantVs, quadrantFs, &uvBuffer, 1, uvAttributes, 2, &rgbaTarget, 1);
        if (quadrant.IsErr()) {
            PrintError("quadrantPipeline", quadrant.GetError());
            return false;
        }
        quadrantPipeline = quadrant.Value();
        Result<RenderPipelineHandle> textured = CreatePipelineSimple(
                device, texturedPipelineLayout, texturedVs, texturedFs, &uvBuffer, 1, uvAttributes, 2, &rgbaTarget,
                1);
        if (textured.IsErr()) {
            PrintError("texturedPipeline", textured.GetError());
            return false;
        }
        texturedPipeline = textured.Value();
        return true;
    }

    void Destroy(WebGL2Device& device) noexcept {
        if (texturedPipeline.IsValid()) (void)device.DestroyRenderPipeline(texturedPipeline);
        if (quadrantPipeline.IsValid()) (void)device.DestroyRenderPipeline(quadrantPipeline);
        if (depthPipeline.IsValid()) (void)device.DestroyRenderPipeline(depthPipeline);
        if (blendPipeline.IsValid()) (void)device.DestroyRenderPipeline(blendPipeline);
        if (solidPipeline.IsValid()) (void)device.DestroyRenderPipeline(solidPipeline);
        if (texturedPipelineLayout.IsValid()) (void)device.DestroyPipelineLayout(texturedPipelineLayout);
        if (emptyLayout.IsValid()) (void)device.DestroyPipelineLayout(emptyLayout);
        if (texturedLayout.IsValid()) (void)device.DestroyBindGroupLayout(texturedLayout);
        if (texturedFs.IsValid()) (void)device.DestroyShaderModule(texturedFs);
        if (texturedVs.IsValid()) (void)device.DestroyShaderModule(texturedVs);
        if (quadrantFs.IsValid()) (void)device.DestroyShaderModule(quadrantFs);
        if (quadrantVs.IsValid()) (void)device.DestroyShaderModule(quadrantVs);
        if (depthVs.IsValid()) (void)device.DestroyShaderModule(depthVs);
        if (solidFs.IsValid()) (void)device.DestroyShaderModule(solidFs);
        if (solidVs.IsValid()) (void)device.DestroyShaderModule(solidVs);
        texturedPipeline = {};
        quadrantPipeline = {};
        depthPipeline = {};
        blendPipeline = {};
        solidPipeline = {};
        texturedPipelineLayout = {};
        emptyLayout = {};
        texturedLayout = {};
        texturedFs = {};
        texturedVs = {};
        quadrantFs = {};
        quadrantVs = {};
        depthVs = {};
        solidFs = {};
        solidVs = {};
    }
};

template <typename Index>
bool CheckIndexedQuad(WebGL2Device& device, const WebGL2SceneAssets& assets, TextureViewHandle target,
                      BufferHandle vertices, IndexFormat format) noexcept {
    // Skip two guard indices. Starting at zero would produce a degenerate strip.
    const Index data[] = {0, 0, 0, 1, 2, 3};
    const Result<BufferHandle> buffer = CreateAndWriteBuffer(
            device, data, sizeof(data), BufferUsage::Index | BufferUsage::CopyDst | BufferUsage::CopySrc);
    if (buffer.IsErr()) {
        PrintError("indexed.create", buffer.GetError());
        return false;
    }
    u8 actual[sizeof(data)]{};
    const Result<void> read = device.ReadBufferRange(buffer.Value(), 0, sizeof(data), Span<u8>(actual, sizeof(actual)));
    bool ok = read.IsOk() && memcmp(actual, data, sizeof(data)) == 0;
    if (ok) {
        const Result<void> draw = SubmitSingleDrawPass(
                device, device.GetAllocatorContext(), target, ColorF{0.0f, 0.0f, 0.0f, 1.0f}, assets.quadrantPipeline,
                BindGroupHandle{}, false, vertices, 4, 1, buffer.Value(), format, 2);
        if (draw.IsErr()) PrintError("indexed.draw", draw.GetError());
        ok = draw.IsOk();
    }
    const Result<void> destroyed = device.DestroyBuffer(buffer.Value());
    ok = ok && destroyed.IsOk() && device.PollGlError() == 0;
    printf("INDEXED bits=%u firstIndex=2 result=%s\n", static_cast<unsigned>(sizeof(Index) * 8), ok ? "PASS" : "FAIL");
    return ok;
}
bool RenderSceneAWebGL2(WebGL2Device& device, const WebGL2SceneAssets& assets, u8* outPixels) noexcept {
    struct Resources {
        TextureHandle tex1{};
        TextureHandle tex2{};
        TextureViewHandle view1{};
        TextureViewHandle view2{};
        SamplerHandle sampler{};
        BindGroupHandle bindGroup{};
        BufferHandle uvBuffer{};
        void Destroy(WebGL2Device& d) noexcept {
            if (bindGroup.IsValid()) (void)d.DestroyBindGroup(bindGroup);
            if (sampler.IsValid()) (void)d.DestroySampler(sampler);
            if (view1.IsValid()) (void)d.DestroyTextureView(view1);
            if (view2.IsValid()) (void)d.DestroyTextureView(view2);
            if (tex1.IsValid()) (void)d.DestroyTexture(tex1);
            if (tex2.IsValid()) (void)d.DestroyTexture(tex2);
            if (uvBuffer.IsValid()) (void)d.DestroyBuffer(uvBuffer);
        }
    };
    Resources res;
    bool ok = true;
    auto fail = [&](const char* what, const Error& error) {
        PrintError(what, error);
        ok = false;
    };
    Result<TextureHandle> tex1 = CreateTexture2DEx(device, kWidth, kHeight, Format::RGBA8Unorm,
                                                   TextureUsage::ColorAttachment | TextureUsage::Sampled |
                                                   TextureUsage::CopySrc);
    if (tex1.IsErr()) fail("sceneA.tex1", tex1.GetError()); else res.tex1 = tex1.Value();
    if (ok) {
        Result<TextureHandle> tex2 = CreateTexture2DEx(device, kWidth, kHeight, Format::RGBA8Unorm,
                                                       TextureUsage::ColorAttachment | TextureUsage::CopySrc);
        if (tex2.IsErr()) fail("sceneA.tex2", tex2.GetError()); else res.tex2 = tex2.Value();
    }
    if (ok) {
        Result<TextureViewHandle> v = CreateView(device, res.tex1);
        if (v.IsErr()) fail("sceneA.view1", v.GetError()); else res.view1 = v.Value();
    }
    if (ok) {
        Result<TextureViewHandle> v = CreateView(device, res.tex2);
        if (v.IsErr()) fail("sceneA.view2", v.GetError()); else res.view2 = v.Value();
    }
    if (ok) {
        SamplerDesc samplerDesc;
        samplerDesc.label = StringView("nearest");
        samplerDesc.minFilter = FilterMode::Nearest;
        samplerDesc.magFilter = FilterMode::Nearest;
        samplerDesc.mipmapFilter = FilterMode::Nearest;
        samplerDesc.addressU = AddressMode::ClampToEdge;
        samplerDesc.addressV = AddressMode::ClampToEdge;
        samplerDesc.addressW = AddressMode::ClampToEdge;
        Result<SamplerHandle> sampler = device.CreateSampler(samplerDesc);
        if (sampler.IsErr()) fail("sceneA.sampler", sampler.GetError()); else res.sampler = sampler.Value();
    }
    if (ok) {
        Result<BufferHandle> buffer =
                CreateAndWriteBuffer(device, kQuadUv, sizeof(kQuadUv), BufferUsage::Vertex | BufferUsage::CopyDst);
        if (buffer.IsErr()) fail("sceneA.uv_buffer", buffer.GetError()); else res.uvBuffer = buffer.Value();
    }
    if (ok) {
        BindGroupEntry entries[2] = {
                {0, BindGroupResource::FromTextureView(res.view1)},
                {1, BindGroupResource::FromSampler(res.sampler)},
        };
        BindGroupDesc groupDesc;
        groupDesc.label = StringView("scene_a_group");
        groupDesc.layout = assets.texturedLayout;
        groupDesc.entries = Span<const BindGroupEntry>(entries, 2);
        Result<BindGroupHandle> group = device.CreateBindGroup(groupDesc);
        if (group.IsErr()) fail("sceneA.bind_group", group.GetError()); else res.bindGroup = group.Value();
    }
    if (ok) {
        ok = CheckIndexedQuad<u16>(device, assets, res.view1, res.uvBuffer, IndexFormat::Uint16);
        if (ok) {
            static u8 pixels[kImageBytes]{};
            FillReference(SceneId::SceneA, g_reference);
            ok = device.ReadTextureRGBA8TopLeft(res.tex1, 0, Span<u8>(pixels, kImageBytes)).IsOk() &&
                 memcmp(pixels, g_reference, kImageBytes) == 0;
        }
        if (ok) ok = CheckIndexedQuad<u32>(device, assets, res.view1, res.uvBuffer, IndexFormat::Uint32);
    }
    if (ok) {
        ColorF black{0.0f, 0.0f, 0.0f, 1.0f};
        Result<void> pass2 = SubmitSingleDrawPass(device, device.GetAllocatorContext(), res.view2, black,
                                                  assets.texturedPipeline, res.bindGroup, true, res.uvBuffer, 4);
        if (pass2.IsErr()) fail("sceneA.pass2", pass2.GetError());
    }
    if (ok) {
        Result<void> readback = device.ReadTextureRGBA8TopLeft(res.tex2, 0, Span<u8>(outPixels, kImageBytes));
        if (readback.IsErr()) fail("sceneA.readback", readback.GetError());
    }
    res.Destroy(device);
    (void)device.WaitIdle();
    return ok;
}

bool RenderSceneBWebGL2(WebGL2Device& device, const WebGL2SceneAssets& assets, u8* outPixels) noexcept {
    struct Resources {
        TextureHandle color{};
        TextureHandle depth{};
        TextureViewHandle colorView{};
        TextureViewHandle depthView{};
        BufferHandle nearBuffer{};
        BufferHandle farBuffer{};
        void Destroy(WebGL2Device& d) noexcept {
            if (colorView.IsValid()) (void)d.DestroyTextureView(colorView);
            if (depthView.IsValid()) (void)d.DestroyTextureView(depthView);
            if (color.IsValid()) (void)d.DestroyTexture(color);
            if (depth.IsValid()) (void)d.DestroyTexture(depth);
            if (nearBuffer.IsValid()) (void)d.DestroyBuffer(nearBuffer);
            if (farBuffer.IsValid()) (void)d.DestroyBuffer(farBuffer);
        }
    };
    Resources res;
    bool ok = true;
    auto fail = [&](const char* what, const Error& error) {
        PrintError(what, error);
        ok = false;
    };
    Result<TextureHandle> color = CreateTexture2DEx(device, kWidth, kHeight, Format::RGBA8Unorm,
                                                    TextureUsage::ColorAttachment | TextureUsage::CopySrc);
    if (color.IsErr()) fail("sceneB.color", color.GetError()); else res.color = color.Value();
    if (ok) {
        Result<TextureHandle> depth = CreateTexture2DEx(device, kWidth, kHeight, Format::D32Float,
                                                        TextureUsage::DepthStencilAttachment);
        if (depth.IsErr()) fail("sceneB.depth", depth.GetError()); else res.depth = depth.Value();
    }
    if (ok) {
        Result<TextureViewHandle> view = CreateView(device, res.color);
        if (view.IsErr()) fail("sceneB.color_view", view.GetError()); else res.colorView = view.Value();
    }
    if (ok) {
        Result<TextureViewHandle> view = CreateView(device, res.depth, TextureAspect::Depth);
        if (view.IsErr()) fail("sceneB.depth_view", view.GetError()); else res.depthView = view.Value();
    }
    if (ok) {
        Result<BufferHandle> buffer =
                CreateAndWriteBuffer(device, kNearQuad, sizeof(kNearQuad), BufferUsage::Vertex | BufferUsage::CopyDst);
        if (buffer.IsErr()) fail("sceneB.near_buffer", buffer.GetError()); else res.nearBuffer = buffer.Value();
    }
    if (ok) {
        Result<BufferHandle> buffer =
                CreateAndWriteBuffer(device, kFarQuad, sizeof(kFarQuad), BufferUsage::Vertex | BufferUsage::CopyDst);
        if (buffer.IsErr()) fail("sceneB.far_buffer", buffer.GetError()); else res.farBuffer = buffer.Value();
    }
    if (ok) {
        Result<void> pass = SubmitSceneBDepthPass(device, device.GetAllocatorContext(), res.colorView, res.depthView,
                                                  assets.depthPipeline, res.nearBuffer, res.farBuffer);
        if (pass.IsErr()) fail("sceneB.pass", pass.GetError());
    }
    if (ok) {
        Result<void> readback = device.ReadTextureRGBA8TopLeft(res.color, 0, Span<u8>(outPixels, kImageBytes));
        if (readback.IsErr()) fail("sceneB.readback", readback.GetError());
    }
    res.Destroy(device);
    (void)device.WaitIdle();
    return ok;
}

bool RenderSceneCWebGL2(WebGL2Device& device, const WebGL2SceneAssets& assets, u8* outPixels) noexcept {
    struct Resources {
        TextureHandle color{};
        TextureViewHandle colorView{};
        BufferHandle foreground{};
        void Destroy(WebGL2Device& d) noexcept {
            if (colorView.IsValid()) (void)d.DestroyTextureView(colorView);
            if (color.IsValid()) (void)d.DestroyTexture(color);
            if (foreground.IsValid()) (void)d.DestroyBuffer(foreground);
        }
    };
    Resources res;
    bool ok = true;
    auto fail = [&](const char* what, const Error& error) {
        PrintError(what, error);
        ok = false;
    };
    Result<TextureHandle> color = CreateTexture2DEx(device, kWidth, kHeight, Format::RGBA8Unorm,
                                                    TextureUsage::ColorAttachment | TextureUsage::CopySrc);
    if (color.IsErr()) fail("sceneC.color", color.GetError()); else res.color = color.Value();
    if (ok) {
        Result<TextureViewHandle> view = CreateView(device, res.color);
        if (view.IsErr()) fail("sceneC.color_view", view.GetError()); else res.colorView = view.Value();
    }
    if (ok) {
        Result<BufferHandle> buffer =
                CreateAndWriteBuffer(device, kBlendQuad, sizeof(kBlendQuad), BufferUsage::Vertex | BufferUsage::CopyDst);
        if (buffer.IsErr()) fail("sceneC.foreground", buffer.GetError()); else res.foreground = buffer.Value();
    }
    if (ok) {
        ColorF clear;
        clear.r = 40.0f / 255.0f;
        clear.g = 80.0f / 255.0f;
        clear.b = 120.0f / 255.0f;
        clear.a = 1.0f;
        Rect2D scissor{8, 8, 24, 20};
        Result<void> pass = SubmitSceneCBlendScissorPass(device, device.GetAllocatorContext(), res.colorView, clear,
                                                         assets.blendPipeline, res.foreground, scissor);
        if (pass.IsErr()) fail("sceneC.pass", pass.GetError());
    }
    if (ok) {
        Result<void> readback = device.ReadTextureRGBA8TopLeft(res.color, 0, Span<u8>(outPixels, kImageBytes));
        if (readback.IsErr()) fail("sceneC.readback", readback.GetError());
    }
    res.Destroy(device);
    (void)device.WaitIdle();
    return ok;
}

// Global allocator/device persist across phase1 -> phase2 browser turn.
static HeapAllocator g_heap;
static Unique<WebGL2Device> g_device;

bool RunNullChecksWebGL2() noexcept {
    const AllocatorContext allocator = g_heap.Context();
    StressResult stress{};
    u32 liveBuffers = 0;
    u32 liveTextures = 0;
    u32 liveTextureViews = 0;
    u32 liveSamplers = 0;
    u32 liveShaders = 0;
    u32 liveBindGroups = 0;
    u32 liveBindGroupLayouts = 0;
    u32 livePipelineLayouts = 0;
    u32 livePipelines = 0;
    u32 pendingDeferred = 0;
    bool stressOk = false;
    bool checksOk = false;
    {
        DeviceDesc desc;
        desc.backend = BackendType::Null;
        Result<Unique<NullDevice>> created = NullDevice::Create(allocator, desc);
        Check(created.IsOk(), "NullDevice::Create");
        if (created.IsOk()) {
            NullDevice& device = *created.Value().Get();
            ShaderModuleDesc vsDesc;
            vsDesc.label = StringView("null_vs");
            vsDesc.stage = ShaderStage::Vertex;
            vsDesc.entryPoint = StringView("main");
            vsDesc.source = StringView("/* null vertex shader */");
            ShaderModuleDesc fsDesc;
            fsDesc.label = StringView("null_fs");
            fsDesc.stage = ShaderStage::Fragment;
            fsDesc.entryPoint = StringView("main");
            fsDesc.source = StringView("/* null fragment shader */");
            Result<ShaderModuleHandle> vs = device.CreateShaderModule(vsDesc);
            Result<ShaderModuleHandle> fs = device.CreateShaderModule(fsDesc);
            Check(vs.IsOk() && fs.IsOk(), "Null shader modules");
            if (vs.IsOk() && fs.IsOk()) {
                const bool valid = RunValidCommandTrace(device, allocator, vs.Value(), fs.Value(), "null");
                const bool invalid = RunInvalidCommandTrace(device, allocator, vs.Value(), fs.Value(), "null");
                Check(valid, "CONF02 null valid trace");
                Check(invalid, "CONF02 null invalid trace");
                stressOk = RunDestroyStress(device, allocator, vs.Value(), fs.Value(), 12, stress);
                Check(stressOk, "CONF04 null stress");
                Check(device.DestroyShaderModule(vs.Value()).IsOk(), "Null destroy vs");
                Check(device.DestroyShaderModule(fs.Value()).IsOk(), "Null destroy fs");
                (void)device.WaitIdle();
                liveBuffers = static_cast<u32>(device.LiveBufferCount());
                liveTextures = static_cast<u32>(device.LiveTextureCount());
                liveTextureViews = static_cast<u32>(device.LiveTextureViewCount());
                liveSamplers = static_cast<u32>(device.LiveSamplerCount());
                liveShaders = static_cast<u32>(device.LiveShaderCount());
                liveBindGroups = static_cast<u32>(device.LiveBindGroupCount());
                liveBindGroupLayouts = static_cast<u32>(device.LiveBindGroupLayoutCount());
                livePipelineLayouts = static_cast<u32>(device.LivePipelineLayoutCount());
                livePipelines = static_cast<u32>(device.LiveRenderPipelineCount());
                pendingDeferred = static_cast<u32>(device.PendingDeferredCount());
                checksOk = valid && invalid;
            }
        }
    }
    const bool allocatorZero = g_heap.ActiveCount() == 0 && g_heap.ActiveBytes() == 0;
    const bool liveZero = liveBuffers == 0 && liveTextures == 0 && liveTextureViews == 0 && liveSamplers == 0 &&
                          liveShaders == 0 && liveBindGroups == 0 && liveBindGroupLayouts == 0 &&
                          livePipelineLayouts == 0 && livePipelines == 0 && pendingDeferred == 0;
    Check(allocatorZero, "Null Foundation allocator returns to zero");
    Check(liveZero, "Null live/deferred counts return to zero");
    const bool ok = checksOk && stressOk && allocatorZero && liveZero;
    printf("CONF04_STRESS backend=null frames=%u maxPendingDeferred=%u liveBuffers=%u liveTextures=%u "
           "liveTextureViews=%u liveSamplers=%u liveShaders=%u liveBindGroups=%u liveBindGroupLayouts=%u "
           "livePipelineLayouts=%u livePipelines=%u pendingDeferred=%u allocatorBlocks=%llu allocatorBytes=%llu "
           "status=%s\n",
           stress.frames, stress.maxPendingDeferred, liveBuffers, liveTextures, liveTextureViews, liveSamplers,
           liveShaders, liveBindGroups, liveBindGroupLayouts, livePipelineLayouts, livePipelines, pendingDeferred,
           static_cast<unsigned long long>(g_heap.ActiveCount()),
           static_cast<unsigned long long>(g_heap.ActiveBytes()), ok ? "PASS" : "FAIL");
    return ok;
}

static u32 g_oldEpoch = 0;

} // namespace

extern "C" {

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_conformance_phase1() {
    printf("CONFORMANCE start backend_set=null,webgl2\n");
    (void)RunNullChecksWebGL2();
    const AllocatorContext allocator = g_heap.Context();
    WebGL2DeviceDesc desc;
    desc.canvasSelector = StringView("#nova-webgl2-fixture");
    desc.width = 65;
    desc.height = 37;
    desc.depth = true;
    desc.alpha = false;
    desc.antialias = false;
    desc.preserveDrawingBuffer = true;
    desc.enableValidation = true;
    {
        String diagnostic(allocator);
        Result<Unique<WebGL2Device>> created = WebGL2Device::Create(allocator, desc, &diagnostic);
        Check(created.IsOk(), "WebGL2Device::Create");
        if (created.IsOk()) {
            g_device = static_cast<Unique<WebGL2Device>&&>(created.Value());
        } else {
            PrintError("WebGL2Device::Create", created.GetError());
            printf("WEBGL2_DIAGNOSTIC %s\n",
                   diagnostic.View().Data() == nullptr ? "" : diagnostic.View().Data());
        }
    }
    WebGL2Device* device = g_device.Get();
    if (device == nullptr) {
        printf("NOVA_CONFORMANCE_PHASE1 failures=%u\n", g_failures);
        return 1;
    }
    const WebGL2ContextInfo& info = device->GetContextInfo();
    printf("WEBGL2_CONTEXT version=%s renderer=%s glsl=%s drawingBuffer=%ux%u\n", info.version, info.renderer,
           info.shadingLanguageVersion, static_cast<unsigned>(info.drawingBufferWidth),
           static_cast<unsigned>(info.drawingBufferHeight));
    g_oldEpoch = device->GetEpoch();
#if defined(__EMSCRIPTEN__)
    {
        BufferDesc bufferDesc;
        bufferDesc.usage = BufferUsage::CopyDst | BufferUsage::CopySrc;
        bufferDesc.size = 16;
        auto target = device->CreateBuffer(bufferDesc);
        Check(target.IsOk(), "C07 upload fault fixture");
        if (target.IsOk()) {
            const u8 bytes[16]{};
            Check(device->WriteBuffer(target.Value(), 0, Span<const u8>(bytes, 4)).IsOk(),
                  "C07 successful prefix upload");
            // Deliver one real GL_INVALID_VALUE without sending a valid upload to the GPU.
            EM_ASM({
                const gl = document.querySelector('#nova-webgl2-fixture').getContext('webgl2');
                const upload = gl.bufferSubData;
                gl.bufferSubData = function(target, offset, source) {
                    gl.bufferSubData = upload;
                    upload.call(gl, target, -1, source);
                };
            });
            const auto failed = device->WriteBuffer(target.Value(), 0, Span<const u8>(bytes, sizeof(bytes)));
            Check(failed.IsErr() && failed.Code() == ErrorCode::InternalError && device->PollGlError() == 0x0501u,
                  "C07 GL upload failure returned");
            Check(device->IsBufferRangeWritten(target.Value(), 0, 4) &&
                          !device->IsBufferRangeWritten(target.Value(), 4, 12),
                  "C07 failed upload preserves only committed prefix");
            Check(device->WriteBuffer(target.Value(), 0, Span<const u8>(bytes, sizeof(bytes))).IsOk() &&
                          device->IsBufferRangeWritten(target.Value(), 0, sizeof(bytes)) &&
                          device->PollGlError() == 0u,
                  "C07 retry publishes full range");
            Check(device->DestroyBuffer(target.Value()).IsOk(), "C07 upload fault cleanup");
        }
    }
#endif
    WebGL2SceneAssets assets;
    bool assetsOk = assets.Create(*device);
    Check(assetsOk, "webgl2 scene assets");
    if (assetsOk) {
        Check(RunValidCommandTrace(*device, allocator, assets.solidVs, assets.solidFs, "webgl2"),
              "CONF02 webgl2 valid trace");
        Check(RunInvalidCommandTrace(*device, allocator, assets.solidVs, assets.solidFs, "webgl2"),
              "CONF02 webgl2 invalid trace");

        FillReference(SceneId::SceneA, g_reference);
        bool sceneOk = RenderSceneAWebGL2(*device, assets, g_sceneA);
        Check(sceneOk, "CONF03 webgl2 Scene A render");
        if (sceneOk) {
            const ImageDiff diff = CompareImages(Span<const u8>(g_sceneA, kImageBytes),
                                                 Span<const u8>(g_reference, kImageBytes));
            PrintSceneCheck("webgl2", SceneId::SceneA, diff, kSceneAMaxChannelDiff, kSceneAMaxDiffPixels);
            Check(WithinGolden(diff, kSceneAMaxChannelDiff, kSceneAMaxDiffPixels), "webgl2 Scene A golden");
            PrintPixel("WEBGL2_SCENE_A_TL", g_sceneA, 0, 0);
            PrintPixel("WEBGL2_SCENE_A_TR", g_sceneA, 63, 0);
            PrintPixel("WEBGL2_SCENE_A_BL", g_sceneA, 0, 63);
            PrintPixel("WEBGL2_SCENE_A_BR", g_sceneA, 63, 63);
            memcpy(g_artifacts[0], g_sceneA, kImageBytes);
            g_artifactValid[0] = 1;
            memcpy(g_artifacts[3], g_sceneA, kImageBytes);
            g_artifactValid[3] = 1;
        }
        FillReference(SceneId::SceneB, g_reference);
        sceneOk = RenderSceneBWebGL2(*device, assets, g_sceneB);
        Check(sceneOk, "CONF03 webgl2 Scene B render");
        if (sceneOk) {
            const ImageDiff diff = CompareImages(Span<const u8>(g_sceneB, kImageBytes),
                                                 Span<const u8>(g_reference, kImageBytes));
            PrintSceneCheck("webgl2", SceneId::SceneB, diff, kSceneBMaxChannelDiff, kSceneBMaxDiffPixels);
            Check(WithinGolden(diff, kSceneBMaxChannelDiff, kSceneBMaxDiffPixels), "webgl2 Scene B golden");
            PrintPixel("WEBGL2_SCENE_B_CORNER", g_sceneB, 0, 0);
            PrintPixel("WEBGL2_SCENE_B_NEAR", g_sceneB, 32, 32);
            memcpy(g_artifacts[1], g_sceneB, kImageBytes);
            g_artifactValid[1] = 1;
        }
        FillReference(SceneId::SceneC, g_reference);
        sceneOk = RenderSceneCWebGL2(*device, assets, g_sceneC);
        Check(sceneOk, "CONF03 webgl2 Scene C render");
        if (sceneOk) {
            const ImageDiff diff = CompareImages(Span<const u8>(g_sceneC, kImageBytes),
                                                 Span<const u8>(g_reference, kImageBytes));
            PrintSceneCheck("webgl2", SceneId::SceneC, diff, kSceneCMaxChannelDiff, kSceneCMaxDiffPixels);
            Check(WithinGolden(diff, kSceneCMaxChannelDiff, kSceneCMaxDiffPixels), "webgl2 Scene C golden");
            PrintPixel("WEBGL2_SCENE_C_BG", g_sceneC, 0, 0);
            PrintPixel("WEBGL2_SCENE_C_INSIDE", g_sceneC, 12, 12);
            PrintPixel("WEBGL2_SCENE_C_OUT_EDGE", g_sceneC, 32, 12);
            memcpy(g_artifacts[2], g_sceneC, kImageBytes);
            g_artifactValid[2] = 1;
        }

        // Sentinel resources kept live across the real context loss.
        Result<BufferHandle> sentinelBuffer = CreateAndWriteBuffer(
                *device, kSolidQuad, sizeof(kSolidQuad), BufferUsage::Vertex | BufferUsage::CopyDst);
        Check(sentinelBuffer.IsOk(), "webgl2 sentinel buffer");
        if (sentinelBuffer.IsOk()) g_oldBuffer = sentinelBuffer.Value();
        Result<TextureHandle> sentinelTexture = CreateTexture2DEx(
                *device, 16, 16, Format::RGBA8Unorm,
                TextureUsage::ColorAttachment | TextureUsage::CopySrc | TextureUsage::Sampled);
        Check(sentinelTexture.IsOk(), "webgl2 sentinel texture");
        if (sentinelTexture.IsOk()) {
            g_oldTexture = sentinelTexture.Value();
            Result<TextureViewHandle> view = CreateView(*device, g_oldTexture);
            Check(view.IsOk(), "webgl2 sentinel view");
            if (view.IsOk()) g_oldView = view.Value();
        }
        SamplerDesc samplerDesc;
        samplerDesc.label = StringView("sentinel_sampler");
        samplerDesc.minFilter = FilterMode::Nearest;
        samplerDesc.magFilter = FilterMode::Nearest;
        samplerDesc.mipmapFilter = FilterMode::Nearest;
        Result<SamplerHandle> sampler = device->CreateSampler(samplerDesc);
        Check(sampler.IsOk(), "webgl2 sentinel sampler");
        if (sampler.IsOk()) g_oldSampler = sampler.Value();
        if (g_oldView.IsValid() && g_oldSampler.IsValid()) {
            BindingLayoutEntry entries[2] = {
                    {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                    {1, BindingType::Sampler, ShaderStage::Fragment, 1},
            };
            BindGroupLayoutDesc layoutDesc;
            layoutDesc.label = StringView("sentinel_layout");
            layoutDesc.group = 0;
            layoutDesc.entries = Span<const BindingLayoutEntry>(entries, 2);
            Result<BindGroupLayoutHandle> layout = device->CreateBindGroupLayout(layoutDesc);
            Check(layout.IsOk(), "webgl2 sentinel layout");
            if (layout.IsOk()) {
                g_oldLayout = layout.Value();
                BindGroupEntry groupEntries[2] = {
                        {0, BindGroupResource::FromTextureView(g_oldView)},
                        {1, BindGroupResource::FromSampler(g_oldSampler)},
                };
                BindGroupDesc groupDesc;
                groupDesc.label = StringView("sentinel_group");
                groupDesc.layout = g_oldLayout;
                groupDesc.entries = Span<const BindGroupEntry>(groupEntries, 2);
                Result<BindGroupHandle> group = device->CreateBindGroup(groupDesc);
                Check(group.IsOk(), "webgl2 sentinel bind group");
                if (group.IsOk()) g_oldBindGroup = group.Value();
            }
        }
        g_oldShader = assets.solidVs;
        g_oldPipeline = assets.solidPipeline;
        g_oldPipelineLayout = assets.emptyLayout;
        if (g_oldView.IsValid()) {
            CommandEncoder oldEncoder;
            CommandEncoderDescriptor oldDesc;
            oldDesc.label = StringView("old_epoch_command");
            if (oldEncoder.Initialize(*device, allocator, oldDesc).IsOk()) {
                RenderPassColorAttachment attachment;
                attachment.view = g_oldView;
                attachment.loadOp = LoadOp::Clear;
                attachment.storeOp = StoreOp::Store;
                attachment.clearValue = ColorF{0.1f, 0.1f, 0.1f, 1.0f};
                RenderPassDesc pass;
                pass.label = StringView("old_epoch_pass");
                pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
                if (oldEncoder.BeginRenderPass(pass).IsOk()) {
                    if (oldEncoder.EndRenderPass().IsOk()) {
                        Result<CommandBuffer> finished = oldEncoder.Finish();
                        if (finished.IsOk()) {
                            g_oldCommand = static_cast<CommandBuffer&&>(finished.Value());
                        }
                    }
                } else {
                    oldEncoder.Abort();
                }
            }
        }
        // C07 negative checks on live WebGL2 BEFORE context loss:
        // (1) Post-seal same-slot generation bump -> zero native draws/clears.
        // (2) Head-of-queue fenceSync timeout protects deferred objects. WebGL2 uses direct uploads.
        // (3) Fence wait failure -> reports & isolates in-flight region without advancing completion.
        {
            const BufferHandle slotBuf1 =
                    CreateAndWriteBuffer(*device, kSolidQuad, sizeof(kSolidQuad),
                                         BufferUsage::Vertex | BufferUsage::CopySrc | BufferUsage::CopyDst)
                            .Value();
            const BufferHandle copyDst =
                    CreateAndWriteBuffer(*device, kSolidQuad, sizeof(kSolidQuad),
                                         BufferUsage::Vertex | BufferUsage::CopyDst)
                            .Value();
            TextureHandle tmpTex{};
            TextureViewHandle tmpView{};
            const Result<TextureHandle> tmpTexRes =
                    CreateTexture2DEx(*device, 16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment);
            Check(tmpTexRes.IsOk(), "C07 webgl2 temp target texture");
            if (tmpTexRes.IsOk()) {
                tmpTex = tmpTexRes.Value();
                const Result<TextureViewHandle> tmpViewRes = CreateView(*device, tmpTex);
                Check(tmpViewRes.IsOk(), "C07 webgl2 temp target view");
                if (tmpViewRes.IsOk()) {
                    tmpView = tmpViewRes.Value();
                }
            }
            if (tmpView.IsValid()) {
                // (1) Post-seal same-slot gen bump: pass 1 has clear+draw, pass 2 copies slotBuf1.
                CommandEncoder enc;
                Check(enc.Initialize(*device, allocator, CommandEncoderDescriptor{}).IsOk(), "C07 genbump init");
                RenderPassColorAttachment ca;
                ca.view = tmpView;
                ca.loadOp = LoadOp::Clear;
                ca.storeOp = StoreOp::Store;
                ca.clearValue = ColorF{0.2f, 0.3f, 0.4f, 1.0f};
                RenderPassDesc pass;
                pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
                Check(enc.BeginRenderPass(pass).IsOk(), "C07 genbump begin");
                Check(enc.SetPipeline(assets.solidPipeline).IsOk(), "C07 genbump pipe");
                Check(enc.SetVertexBuffer(0, copyDst, 0).IsOk(), "C07 genbump vb");
                Check(enc.Draw(4, 1, 0, 0).IsOk(), "C07 genbump draw");
                Check(enc.EndRenderPass().IsOk(), "C07 genbump end");
                Check(enc.CopyBufferToBuffer(slotBuf1, 0, copyDst, 0, 16).IsOk(), "C07 genbump copy");
                Result<CommandBuffer> sealed = enc.Finish();
                Check(sealed.IsOk(), "C07 genbump finish");
                Check(device->WaitIdle().IsOk(), "C07 wait idle before destroy");
                Check(device->DestroyBuffer(slotBuf1).IsOk(), "C07 destroy slotBuf1");
                const size_t beforeWrite = device->GetUploadRing().UsedBytes();
                Result<BufferHandle> slotBuf2 = CreateAndWriteBuffer(
                        *device, kSolidQuad, sizeof(kSolidQuad),
                        BufferUsage::Vertex | BufferUsage::CopySrc | BufferUsage::CopyDst);
                Check(slotBuf2.IsOk() && slotBuf2.Value().Index() == slotBuf1.Index() &&
                              slotBuf2.Value().Generation() == slotBuf1.Generation() + 1u,
                      "C07 webgl2 same-slot generation bumped");
                // RFC-0012 WP-03 replaces the WebGL2 staging copy with glBufferSubData.
                // Inspect the result only in this test, outside the upload path.
                u8 uploaded[sizeof(kSolidQuad)]{};
                Check(slotBuf2.IsOk() && beforeWrite == 0u && device->GetUploadRing().UsedBytes() == beforeWrite &&
                              device->ReadBufferRange(slotBuf2.Value(), 0, sizeof(uploaded),
                                                      Span<u8>(uploaded, sizeof(uploaded))).IsOk() &&
                              memcmp(uploaded, kSolidQuad, sizeof(uploaded)) == 0,
                      "C07 webgl2 direct upload preserves vertex bytes without CPU ring staging");
                const WebGL2SyncStats beforeStats = device->GetSyncStats();
                const u64 beforeToken = device->LastSubmittedToken().value;
                const Result<SubmissionToken> staleSub = device->Submit(sealed.Value());
                const WebGL2SyncStats afterStats = device->GetSyncStats();
                Check(staleSub.IsErr() && staleSub.Code() == ErrorCode::InvalidHandle,
                      "C07 webgl2 post-seal gen-bump rejected");
                Check(afterStats.nativeDrawCalls == beforeStats.nativeDrawCalls &&
                              afterStats.nativeClearCalls == beforeStats.nativeClearCalls &&
                              afterStats.nativeCopyCalls == beforeStats.nativeCopyCalls &&
                              device->LastSubmittedToken().value == beforeToken,
                      "C07 webgl2 post-seal gen-bump issued ZERO native GL commands");

                // (2) Head-of-queue fenceSync timeout keeps deferred objects protected.
                CommandEncoder fEnc;
                Check(fEnc.Initialize(*device, allocator, CommandEncoderDescriptor{}).IsOk(), "C07 fence init");
                Check(fEnc.BeginRenderPass(pass).IsOk(), "C07 fence begin");
                Check(fEnc.EndRenderPass().IsOk(), "C07 fence end");
                Result<CommandBuffer> fCmd = fEnc.Finish();
                Check(fCmd.IsOk(), "C07 fence finish");
                const u64 completedBefore = device->CompletedSubmissionValue();
                const Result<SubmissionToken> fTok = device->Submit(fCmd.Value());
                Check(fTok.IsOk() && !device->IsComplete(fTok.Value()),
                      "C07 webgl2 submission starts in-flight (not immediately completed)");
                const size_t uploadUsedInFlight = device->GetUploadRing().UsedBytes();
                Check(uploadUsedInFlight == 0u, "C07 webgl2 in-flight batch needs no CPU upload ring");
                Check(device->DestroyBuffer(slotBuf2.Value()).IsOk(), "C07 destroy in-flight buffer");
                Check(device->PendingDeferredCount() >= 1u, "C07 webgl2 deferred deletion queued while in-flight");
                const WebGL2SyncStats preTimeout = device->GetSyncStats();
                device->SimulateNextFenceTimeoutsForTest(2u);
                device->Poll();
                device->Poll();
                const WebGL2SyncStats postTimeout = device->GetSyncStats();
                Check(postTimeout.fenceTimeouts == preTimeout.fenceTimeouts + 2u &&
                              postTimeout.fencesDeleted == preTimeout.fencesDeleted &&
                              device->CompletedSubmissionValue() == completedBefore &&
                              !device->IsComplete(fTok.Value()) && device->PendingDeferredCount() >= 1u &&
                              device->GetUploadRing().UsedBytes() == uploadUsedInFlight,
                      "C07 webgl2 fence timeout retains in-flight sync/deferred and leaves the CPU ring empty");
                // Older GPU work already owns the entire retirement queue. A shader
                // rejected by the GL compiler has never belonged to a submission.
                const auto liveBefore = device->LiveShaderCount();
                const auto pendingBefore = device->PendingDeferredCount();
                BufferDesc filler{};
                filler.usage = BufferUsage::CopyDst;
                filler.size = 16u;
                for (size_t n = pendingBefore; n < 256u; ++n) {
                    const auto h = device->CreateBuffer(filler);
                    Check(h.IsOk() && device->DestroyBuffer(h.Value()).IsOk(), "C07 fill deferred queue");
                }
                Check(device->PendingDeferredCount() == 256u, "C07 deferred queue saturated");
                ShaderModuleDesc bad{};
                bad.stage = ShaderStage::Vertex;
                bad.entryPoint = StringView("main");
                bad.source = StringView("#version 300 es\nvoid main() { not_a_glsl_identifier = 1; }");
                const auto rejected = device->CreateShaderModule(bad);
                printf("C07_QUEUE code=%u pending=%u liveBefore=%u liveAfter=%u complete=%u\n",
                       static_cast<unsigned>(rejected.Code()), static_cast<unsigned>(device->PendingDeferredCount()),
                       static_cast<unsigned>(liveBefore), static_cast<unsigned>(device->LiveShaderCount()),
                       static_cast<unsigned>(device->IsComplete(fTok.Value())));
                Check(rejected.IsErr() && rejected.Code() == ErrorCode::CompileFailed &&
                              device->LiveShaderCount() == liveBefore && device->PendingDeferredCount() == 256u &&
                              !device->IsComplete(fTok.Value()),
                      "C07 unpublished shader reclaimed without retiring older work");
                Check(device->WaitIdle().IsOk(), "C07 webgl2 WaitIdle retires timed-out fence");
                ShaderModuleHandle retryShader{};
                Check(device->LiveShaderCount() == liveBefore, "C07 no orphan shader after deferred drain");
                Check(CreateWebGLShaper(*device, kSolidVS, ShaderStage::Vertex, retryShader) &&
                              device->DestroyShaderModule(retryShader).IsOk() && device->LiveShaderCount() == liveBefore,
                      "C07 compile and release after failed candidate");
                Check(device->IsComplete(fTok.Value()) && device->PendingDeferredCount() == 0u &&
                              device->GetUploadRing().UsedBytes() == 0u &&
                              device->GetSyncStats().inFlightBatches == 0u,
                      "C07 webgl2 completion reclaims deferred objects and leaves the CPU ring empty");

                // (3) Fence wait failure reports & isolates in-flight region (verified right before context loss).
                const Result<SubmissionToken> fTok2 = device->Submit(fCmd.Value());
                Check(fTok2.IsOk(), "C07 webgl2 submit for fence wait failure check");
                const u64 completedBeforeFail = device->CompletedSubmissionValue();
                const u64 deletedBeforeFail = device->GetSyncStats().fencesDeleted;
                device->SimulateNextFenceWaitFailureForTest();
                device->Poll();
                const WebGL2SyncStats failStats = device->GetSyncStats();
                Check(failStats.syncFaulted && failStats.fenceWaitFailures >= 1u &&
                              failStats.fencesDeleted == deletedBeforeFail &&
                              device->CompletedSubmissionValue() == completedBeforeFail &&
                              !device->IsComplete(fTok2.Value()),
                      "C07 webgl2 fence wait failure reports and isolates in-flight region");
                Check(device->Submit(fCmd.Value()).IsErr(),
                      "C07 webgl2 isolated sync queue rejects subsequent submissions until rebuild");
                // Clean up temp resources after context loss reset below.
                printf("C07_WEBGL2_PRELOSS zeroNativeDrawOnStale=1 fenceTimeouts=%llu syncIsolated=%d status=PASS\n",
                       static_cast<unsigned long long>(postTimeout.fenceTimeouts), failStats.syncFaulted ? 1 : 0);
            }
        }

        printf("CONF05_PRELOSS backend=webgl2 epoch=%u recoveryPreCorner=(%u,%u,%u,%u)\n",
               static_cast<unsigned>(g_oldEpoch), static_cast<unsigned>(g_sceneA[0]),
               static_cast<unsigned>(g_sceneA[1]), static_cast<unsigned>(g_sceneA[2]),
               static_cast<unsigned>(g_sceneA[3]));
        // Use independent contexts for the explicit test hook and for a loss
        // observed by Submit before the queued browser event can run.
        const bool lossOnSubmit = EM_ASM_INT({
            return new URLSearchParams(window.location.search).get('observeLoss') === '1' ? 1 : 0;
        }) != 0;
        if (lossOnSubmit) {
            const bool triggered = EM_ASM_INT({
                const gl = document.getElementById('nova-webgl2-fixture').getContext('webgl2');
                const ext = gl && gl.getExtension('WEBGL_lose_context');
                if (!ext || window.__lostSeen) return 0;
                window.__novaLoseExt = ext;
                ext.loseContext();
                return gl.isContextLost() && !window.__lostSeen ? 1 : 0;
            }) != 0;
            Check(triggered, "webgl2 real loss before event dispatch");
            const auto lossSubmit = device->Submit(g_oldCommand);
            Check(lossSubmit.Code() == ErrorCode::DeviceLost, "webgl2 Submit discovers real context loss");
        } else {
            Result<void> lost = device->TriggerContextLossForTest();
            Check(lost.IsOk(), "webgl2 TriggerContextLossForTest");
            if (lost.IsErr()) {
                PrintError("TriggerContextLossForTest", lost.GetError());
            }
        }
        printf("C07_LOSS_MODE source=%s\n", lossOnSubmit ? "submit" : "hook");
        const bool lostNow = device->IsContextLost() && device->IsLost() &&
                             device->LostReason() == ErrorCode::DeviceLost;
        const bool oldRejected =
                device->GetBufferDesc(g_oldBuffer).IsErr() && device->GetTextureDesc(g_oldTexture).IsErr() &&
                device->GetTextureViewTexture(g_oldView).IsErr() && device->GetShaderStage(g_oldShader).IsErr() &&
                device->GetRenderPipelineInfo(g_oldPipeline).IsErr() &&
                device->GetBindGroupLayoutHandle(g_oldBindGroup).IsErr() &&
                device->GetPipelineLayoutGroupCount(g_oldPipelineLayout).IsErr();
        const Result<SubmissionToken> oldSubmit = device->Submit(g_oldCommand);
        BufferDesc tempDesc;
        tempDesc.usage = BufferUsage::Vertex;
        tempDesc.size = 16;
        const Result<BufferHandle> lostCreate = device->CreateBuffer(tempDesc);
        Check(lostNow, "webgl2 lost state");
        Check(oldRejected, "webgl2 old handles rejected while lost");
        Check(oldSubmit.IsErr() && oldSubmit.Code() == ErrorCode::DeviceLost,
              "webgl2 old command rejected while lost");
        Check(lostCreate.IsErr() && lostCreate.Code() == ErrorCode::DeviceLost,
              "webgl2 CreateBuffer returns DeviceLost while lost");
        printf("CONF05_LOSS backend=webgl2 lost=1 epoch=%u oldHandlesRejected=%d oldSubmitCode=%u "
               "oldCreateCode=%u status=%s\n",
               static_cast<unsigned>(device->GetEpoch()), oldRejected ? 1 : 0,
               static_cast<unsigned>(oldSubmit.Code()), static_cast<unsigned>(lostCreate.Code()),
               lostNow && oldRejected && oldSubmit.IsErr() && lostCreate.Code() == ErrorCode::DeviceLost ? "PASS"
                                                                                                      : "FAIL");
        g_phase1Lost = lostNow;
    } else {
        Check(false, "webgl2 assets setup");
    }
    printf("NOVA_CONFORMANCE_PHASE1 failures=%u\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_conformance_phase2() {
    WebGL2Device* device = g_device.Get();
    Check(device != nullptr, "webgl2 device present in phase2");
    Check(g_phase1Lost, "webgl2 phase1 triggered context loss");
    if (device == nullptr || !g_phase1Lost) {
        printf("CONFORMANCE summary backend_set=null,webgl2 failures=%u status=FAIL\n", g_failures);
        return 1;
    }
    const AllocatorContext allocator = g_heap.Context();
    // C07 negative check: first rebuild failure during context recovery keeps device lost & retryable.
    device->SimulateNextRestoreFailureForTest();
    Result<void> firstRestoreFail = device->FinishContextRestoreForTest();
    Check(firstRestoreFail.IsErr() && firstRestoreFail.Code() == ErrorCode::InternalError && device->IsLost(),
          "C07 webgl2 first restore failure leaves device lost and retryable");
    Result<void> restored = device->FinishContextRestoreForTest();
    Check(restored.IsOk(), "webgl2 FinishContextRestoreForTest");
    if (restored.IsErr()) {
        PrintError("FinishContextRestoreForTest", restored.GetError());
    }
    const WebGL2ContextInfo& info = device->GetContextInfo();
    const bool restoreState = !device->IsContextLost() && !device->IsLost() &&
                              device->LostReason() == ErrorCode::Ok && info.isWebGL2 &&
                              info.contextGeneration > 1u && device->GetEpoch() != g_oldEpoch;
    Check(restoreState, "webgl2 restored device state/epoch/generation");
    printf("WEBGL2_RESTORED generation=%u oldEpoch=%u newEpoch=%u version=%s renderer=%s\n",
           static_cast<unsigned>(info.contextGeneration), static_cast<unsigned>(g_oldEpoch),
           static_cast<unsigned>(device->GetEpoch()), info.version, info.renderer);
    Result<NormalizedBufferDesc> oldBufferDesc = device->GetBufferDesc(g_oldBuffer);
    Result<NormalizedTextureDesc> oldTextureDesc = device->GetTextureDesc(g_oldTexture);
    const Result<TextureHandle> oldViewTexture = device->GetTextureViewTexture(g_oldView);
    const Result<ShaderStage> oldShaderStage = device->GetShaderStage(g_oldShader);
    const Result<const RenderPipelineInfo*> oldPipelineInfo = device->GetRenderPipelineInfo(g_oldPipeline);
    const Result<BindGroupLayoutHandle> oldBindGroupLayout = device->GetBindGroupLayoutHandle(g_oldBindGroup);
    const Result<u32> oldLayoutGroups = device->GetPipelineLayoutGroupCount(g_oldPipelineLayout);
    const WebGL2SyncStats preOldSubmit = device->GetSyncStats();
    const Result<SubmissionToken> oldSubmit = device->Submit(g_oldCommand);
    const WebGL2SyncStats postOldSubmit = device->GetSyncStats();
    const bool oldCrossContext =
            oldBufferDesc.IsErr() && oldBufferDesc.Code() == ErrorCode::CrossContext &&
            oldTextureDesc.IsErr() && oldTextureDesc.Code() == ErrorCode::CrossContext &&
            oldViewTexture.IsErr() && oldShaderStage.IsErr() && oldPipelineInfo.IsErr() &&
            oldBindGroupLayout.IsErr() && oldLayoutGroups.IsErr() && oldSubmit.IsErr() &&
            oldSubmit.Code() == ErrorCode::CrossContext &&
            postOldSubmit.nativeDrawCalls == preOldSubmit.nativeDrawCalls &&
            postOldSubmit.nativeClearCalls == preOldSubmit.nativeClearCalls;
    g_oldCommand = CommandBuffer();
    Check(oldCrossContext, "webgl2 restored device rejects old-epoch handles CrossContext");

    WebGL2SceneAssets assets;
    bool assetsOk = assets.Create(*device);
    Check(assetsOk, "webgl2 rebuilt assets");
    if (assetsOk) {
        const bool recoveryOk = RenderSceneAWebGL2(*device, assets, g_recoveryPost);
        Check(recoveryOk, "CONF05 webgl2 recovery frame render");
        if (recoveryOk) {
            const ImageDiff diff = CompareImages(Span<const u8>(g_sceneA, kImageBytes),
                                                 Span<const u8>(g_recoveryPost, kImageBytes));
            FillReference(SceneId::Recovery, g_reference);
            const ImageDiff postRef = CompareImages(Span<const u8>(g_recoveryPost, kImageBytes),
                                                    Span<const u8>(g_reference, kImageBytes));
            const bool pass = WithinGolden(diff, kRecoveryMaxChannelDiff, kRecoveryMaxDiffPixels) &&
                              WithinGolden(postRef, kRecoveryMaxChannelDiff, kRecoveryMaxDiffPixels);
            Check(pass, "CONF05 webgl2 pre/post recovery golden");
            memcpy(g_artifacts[4], g_recoveryPost, kImageBytes);
            g_artifactValid[4] = 1;
            PrintPixel("WEBGL2_RECOVERY_POST_TL", g_recoveryPost, 0, 0);
            PrintPixel("WEBGL2_RECOVERY_POST_BR", g_recoveryPost, 63, 63);
            printf("CONF05_RECOVERY backend=webgl2 oldEpoch=%u newEpoch=%u oldEpochHandlesRejected=%d "
                   "prePostMaxChannelDiff=%u prePostDiffPixels=%u postVsRefMaxChannelDiff=%u "
                   "postVsRefDiffPixels=%u status=%s\n",
                   static_cast<unsigned>(g_oldEpoch), static_cast<unsigned>(device->GetEpoch()),
                   oldCrossContext ? 1 : 0, diff.maxChannelDiff, diff.diffPixels, postRef.maxChannelDiff,
                   postRef.diffPixels, pass && oldCrossContext ? "PASS" : "FAIL");
        }
        assets.Destroy(*device);
        (void)device->WaitIdle();
    }

    // CONF-04 stress: create/submit/destroy in-flight resources across 12 frames.
    ShaderModuleHandle stressVs{};
    ShaderModuleHandle stressFs{};
    const bool stressShaders = CreateWebGLShaper(*device, kTexturedVS, ShaderStage::Vertex, stressVs) &&
                               CreateWebGLShaper(*device, kTexturedFS, ShaderStage::Fragment, stressFs);
    Check(stressShaders, "webgl2 stress shaders");
    StressResult stress{};
    bool stressOk = false;
    if (stressShaders) {
        stressOk = RunDestroyStress(*device, allocator, stressVs, stressFs, 12, stress);
        Check(stressOk, "CONF04 webgl2 stress");
        Check(device->DestroyShaderModule(stressVs).IsOk(), "webgl2 destroy stress vs");
        Check(device->DestroyShaderModule(stressFs).IsOk(), "webgl2 destroy stress fs");
        (void)device->WaitIdle();
    }
    const u32 liveBuffers = static_cast<u32>(device->LiveBufferCount());
    const u32 liveTextures = static_cast<u32>(device->LiveTextureCount());
    const u32 liveViews = static_cast<u32>(device->LiveTextureViewCount());
    const u32 liveSamplers = static_cast<u32>(device->LiveSamplerCount());
    const u32 liveShaders = static_cast<u32>(device->LiveShaderCount());
    const u32 liveBindGroups = static_cast<u32>(device->LiveBindGroupCount());
    const u32 liveLayouts = static_cast<u32>(device->LiveBindGroupLayoutCount());
    const u32 livePipelineLayouts = static_cast<u32>(device->LivePipelineLayoutCount());
    const u32 livePipelines = static_cast<u32>(device->LiveRenderPipelineCount());
    const u32 pending = static_cast<u32>(device->PendingDeferredCount());
    const u32 pollErrors = device->PollGlError();
    const bool liveZero = liveBuffers == 0 && liveTextures == 0 && liveViews == 0 && liveSamplers == 0 &&
                          liveShaders == 0 && liveBindGroups == 0 && liveLayouts == 0 &&
                          livePipelineLayouts == 0 && livePipelines == 0 && pending == 0;
    const bool stressPass = stressOk && liveZero && pollErrors == 0;
    Check(liveZero, "webgl2 stress live/deferred counts zero");
    Check(pollErrors == 0, "webgl2 PollGlError zero after stress");
    printf("CONF04_STRESS backend=webgl2 frames=%u maxPendingDeferred=%u liveBuffers=%u liveTextures=%u "
           "liveTextureViews=%u liveSamplers=%u liveShaders=%u liveBindGroups=%u liveBindGroupLayouts=%u "
           "livePipelineLayouts=%u livePipelines=%u pendingDeferred=%u pollGlErrors=%u status=%s\n",
           stress.frames, stress.maxPendingDeferred, liveBuffers, liveTextures, liveViews, liveSamplers,
           liveShaders, liveBindGroups, liveLayouts, livePipelineLayouts, livePipelines, pending, pollErrors,
           stressPass ? "PASS" : "FAIL");

    g_device.Reset();
    const bool allocatorZero = g_heap.ActiveCount() == 0 && g_heap.ActiveBytes() == 0;
    Check(allocatorZero, "webgl2 Foundation allocator returns to zero");
    printf("CONF04_ALLOC backend=webgl2 allocatorBlocks=%llu allocatorBytes=%llu invalidDeallocations=%llu "
           "status=%s\n",
           static_cast<unsigned long long>(g_heap.ActiveCount()),
           static_cast<unsigned long long>(g_heap.ActiveBytes()),
           static_cast<unsigned long long>(g_heap.InvalidDeallocationCount()), allocatorZero ? "PASS" : "FAIL");
    printf("CONFORMANCE summary backend_set=null,webgl2 failures=%u status=%s\n", g_failures,
           g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_conformance_artifact_count() { return static_cast<int>(kArtifactCount); }

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_conformance_artifact_size(int index) {
    if (index < 0 || index >= static_cast<int>(kArtifactCount) || g_artifactValid[index] == 0) {
        return 0;
    }
    return static_cast<int>(kImageBytes);
}

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_conformance_artifact_ptr(int index) {
    if (index < 0 || index >= static_cast<int>(kArtifactCount) || g_artifactValid[index] == 0) {
        return 0;
    }
    return static_cast<int>(reinterpret_cast<uintptr_t>(&g_artifacts[index][0]));
}

} // extern "C"

int main() {
    printf("NOVA_CONFORMANCE webgl2 modular entry points: phase1, phase2\n");
    return 0;
}
