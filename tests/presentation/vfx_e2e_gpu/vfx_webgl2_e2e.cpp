// Live Chrome WebGL2 End-to-End GPU Verification for V01 Analytic Particles & V07 Trails.
// Strict ADR-0012 zero STL containers! Compiles with Emscripten to WASM + WebGL2Device.

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

#include "analytic/analytic_birth_page.hpp"
#include "analytic/analytic_curve_table.hpp"
#include "analytic/analytic_eval.hpp"
#include "analytic/analytic_runtime.hpp"
#include "analytic/analytic_types.hpp"
#include "commands/command_encoder.hpp"
#include "geometry.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "vfx_analytic_webgl2_shaders.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::render;
using namespace nova::render::geometry;
using namespace nova::vfx;
using namespace nova::vfx::analytic;

// Minimal GLSL ES 3.00 trail shader for WebGL2 V07 Vertex2D rendering.
static const char* kWebGL2TrailVsGlsl = R"GLSL(#version 300 es
layout(std140) uniform TrailParams_std140 {
    vec4 bounds;
    vec4 flags;
} uTrail;
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec2 aUv;
out vec4 vColor;
out vec2 vUv;
void main() {
    float invW = 1.0 / max(uTrail.bounds.z - uTrail.bounds.x, 1e-6);
    float invH = 1.0 / max(uTrail.bounds.w - uTrail.bounds.y, 1e-6);
    float ndcX = ((aPos.x - uTrail.bounds.x) * invW) * 2.0 - 1.0;
    float ndcY = ((aPos.y - uTrail.bounds.y) * invH) * 2.0 - 1.0;
    gl_Position = vec4(ndcX, ndcY, 0.0, 1.0);
    vColor = aColor;
    vUv = aUv;
}
)GLSL";

static const char* kWebGL2TrailFsGlsl = R"GLSL(#version 300 es
precision mediump float;
in vec4 vColor;
in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vec4(vColor.rgb, 1.0);
}
)GLSL";

struct ViewportParamsStd140 {
    float viewport[4]{};
    float viewportY[4]{};
};
static_assert(sizeof(ViewportParamsStd140) == 32u, "ViewportParamsStd140 must be 32 B");

struct TrailParamsStd140 {
    float bounds[4]{};
    float flags[4]{};
};
static_assert(sizeof(TrailParamsStd140) == 32u, "TrailParamsStd140 must be 32 B");

// Global report & up to 3 encoded PNG captures for JS/Python extraction.
char gReportJson[8192]{};
constexpr uint32_t kMaxPngs = 3u;
uint8_t* gPngBufs[kMaxPngs]{};
uint32_t gPngSizes[kMaxPngs]{};

void EscapeJsonString(const char* src, size_t srcLen, char* dst, size_t dstCap) noexcept {
    if (dst == nullptr || dstCap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t out = 0u;
    const size_t limit = dstCap - 1u;
    for (size_t i = 0u; i < srcLen; ++i) {
        const unsigned char ch = static_cast<unsigned char>(src[i]);
        const char* esc = nullptr;
        char uBuf[7]{};
        size_t escLen = 0u;
        switch (ch) {
            case '"': esc = "\\\""; escLen = 2u; break;
            case '\\': esc = "\\\\"; escLen = 2u; break;
            case '\b': esc = "\\b"; escLen = 2u; break;
            case '\f': esc = "\\f"; escLen = 2u; break;
            case '\n': esc = "\\n"; escLen = 2u; break;
            case '\r': esc = "\\r"; escLen = 2u; break;
            case '\t': esc = "\\t"; escLen = 2u; break;
            default:
                if (ch < 0x20u) {
                    const int n = snprintf(uBuf, sizeof(uBuf), "\\u%04x", static_cast<unsigned>(ch));
                    if (n == 6) {
                        esc = uBuf;
                        escLen = 6u;
                    }
                }
                break;
        }
        if (esc != nullptr) {
            if (out + escLen > limit) {
                break;
            }
            memcpy(dst + out, esc, escLen);
            out += escLen;
        } else {
            if (out + 1u > limit) {
                break;
            }
            dst[out++] = static_cast<char>(ch);
        }
    }
    dst[out] = '\0';
}

[[nodiscard]] double JsonSafeFinite(double v, bool& allFinite) noexcept {
    if (!isfinite(v)) {
        allFinite = false;
        return 0.0;
    }
    return v;
}

[[nodiscard]] size_t CountLiveWebGL2Resources(const WebGL2Device& dev) noexcept {
    return dev.LiveBufferCount() + dev.LiveTextureCount() + dev.LiveTextureViewCount() +
           dev.LiveSamplerCount() + dev.LiveShaderCount() + dev.LiveBindGroupLayoutCount() +
           dev.LiveBindGroupCount() + dev.LivePipelineLayoutCount() + dev.LiveRenderPipelineCount() +
           dev.LiveFenceCount() + dev.LiveSwapchainCount();
}

void WriteFailJson(const char* stage, const char* err, size_t errLen) noexcept {
    char escStage[128]{};
    char escErr[1024]{};
    EscapeJsonString(stage, stage ? strlen(stage) : 0u, escStage, sizeof(escStage));
    EscapeJsonString(err, errLen, escErr, sizeof(escErr));
    snprintf(gReportJson, sizeof(gReportJson), "{\"status\":\"FAIL\",\"stage\":\"%s\",\"err\":\"%s\"}",
             escStage, escErr);
}

void ClearStoredPngs() noexcept {
    for (uint32_t i = 0u; i < kMaxPngs; ++i) {
        if (gPngBufs[i] != nullptr) {
            free(gPngBufs[i]);
            gPngBufs[i] = nullptr;
            gPngSizes[i] = 0u;
        }
    }
}

uint32_t PngCrc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= data[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

bool PushBE32(Array<uint8_t>& out, uint32_t v) noexcept {
    return out.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
}

void StoreRgba8Png(AllocatorContext alloc, uint32_t slot, uint32_t w, uint32_t h, const uint8_t* rgba) noexcept {
    if (slot >= kMaxPngs || !rgba || w == 0u || h == 0u) {
        return;
    }
    const uint32_t stride = w * 4u + 1u;
    const uint32_t rawLen = stride * h;
    const uint32_t blocks = (rawLen + 65534u) / 65535u;
    const uint32_t idatLen = 6u + rawLen + blocks * 5u;

    Array<uint8_t> png(alloc);
    if (!png.Reserve(64u + idatLen)) {
        return;
    }
    static constexpr uint8_t kSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    for (uint32_t i = 0u; i < 8u; ++i) {
        if (!png.TryPushBack(kSig[i])) return;
    }
    auto beginChunk = [&](uint32_t len, const char tag[4]) -> bool {
        return PushBE32(png, len) && png.TryPushBack(static_cast<uint8_t>(tag[0])) &&
               png.TryPushBack(static_cast<uint8_t>(tag[1])) && png.TryPushBack(static_cast<uint8_t>(tag[2])) &&
               png.TryPushBack(static_cast<uint8_t>(tag[3]));
    };
    auto endChunk = [&](uint32_t len) -> bool {
        return PushBE32(png, PngCrc32(png.Data() + png.Size() - len - 4u, static_cast<size_t>(len) + 4u));
    };
    if (!beginChunk(13u, "IHDR") || !PushBE32(png, w) || !PushBE32(png, h) || !png.TryPushBack(8u) ||
        !png.TryPushBack(6u) || !png.TryPushBack(0u) || !png.TryPushBack(0u) || !png.TryPushBack(0u) ||
        !endChunk(13u) || !beginChunk(idatLen, "IDAT") || !png.TryPushBack(0x78u) || !png.TryPushBack(0x01u)) {
        return;
    }
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    uint32_t at = 0u;
    while (at < rawLen) {
        const uint32_t n = (rawLen - at < 65535u) ? (rawLen - at) : 65535u;
        const uint16_t n16 = static_cast<uint16_t>(n);
        const uint16_t nn16 = static_cast<uint16_t>(~n16);
        if (!png.TryPushBack((at + n == rawLen) ? 1u : 0u) ||
            !png.TryPushBack(static_cast<uint8_t>(n16 & 0xFFu)) ||
            !png.TryPushBack(static_cast<uint8_t>(n16 >> 8u)) ||
            !png.TryPushBack(static_cast<uint8_t>(nn16 & 0xFFu)) ||
            !png.TryPushBack(static_cast<uint8_t>(nn16 >> 8u))) {
            return;
        }
        for (uint32_t j = 0u; j < n; ++j, ++at) {
            const uint32_t row = at / stride;
            const uint32_t col = at % stride;
            const uint8_t v = (col == 0u) ? 0u : rgba[static_cast<size_t>(row) * w * 4u + (col - 1u)];
            if (!png.TryPushBack(v)) return;
            s1 = (s1 + v) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
    }
    if (!PushBE32(png, (s2 << 16u) | s1) || !endChunk(idatLen) || !beginChunk(0u, "IEND") || !endChunk(0u)) {
        return;
    }
    if (gPngBufs[slot] != nullptr) {
        free(gPngBufs[slot]);
        gPngBufs[slot] = nullptr;
        gPngSizes[slot] = 0u;
    }
    uint8_t* copied = static_cast<uint8_t*>(malloc(png.Size()));
    if (copied == nullptr) {
        return;
    }
    memcpy(copied, png.Data(), png.Size());
    gPngBufs[slot] = copied;
    gPngSizes[slot] = static_cast<uint32_t>(png.Size());
}

void SortDoubles(double* vals, uint32_t n) noexcept {
    for (uint32_t i = 1u; i < n; ++i) {
        const double key = vals[i];
        uint32_t j = i;
        while (j > 0u && vals[j - 1u] > key) {
            vals[j] = vals[j - 1u];
            --j;
        }
        vals[j] = key;
    }
}

uint32_t CountLitPixels(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1,
                        uint32_t y1) noexcept {
    uint32_t count = 0u;
    const uint32_t ex = x1 < w ? x1 : w;
    const uint32_t ey = y1 < h ? y1 : h;
    for (uint32_t y = y0; y < ey; ++y) {
        for (uint32_t x = x0; x < ex; ++x) {
            const size_t off = (static_cast<size_t>(y) * w + x) * 4u;
            if (rgba[off + 0u] > 4u || rgba[off + 1u] > 4u || rgba[off + 2u] > 4u) {
                ++count;
            }
        }
    }
    return count;
}

uint32_t CountDiffPixels(const uint8_t* a, const uint8_t* b, size_t byteLen) noexcept {
    uint32_t diff = 0u;
    for (size_t i = 0u; i + 3u < byteLen; i += 4u) {
        if (a[i] != b[i] || a[i + 1u] != b[i + 1u] || a[i + 2u] != b[i + 2u] || a[i + 3u] != b[i + 3u]) {
            ++diff;
        }
    }
    return diff;
}

struct AnalyticGlPipelineSet {
    BufferHandle quadVb{};
    BufferHandle quadIb{};
    BufferHandle frameUbo{};
    BufferHandle analyticUbo{};
    TextureHandle srcTex{};
    TextureViewHandle srcView{};
    SamplerHandle srcSamp{};
    BindGroupLayoutHandle bgl0{};
    BindGroupLayoutHandle bgl1{};
    PipelineLayoutHandle pipeLayout{};
    ShaderModuleHandle vs{};
    ShaderModuleHandle fsAlpha{};
    ShaderModuleHandle fsDiag{};
    RenderPipelineHandle psoAlpha{};
    RenderPipelineHandle psoDiag{};
    BindGroupHandle bg0{};

    bool Init(WebGL2Device& dev, char* failBuf, size_t failCap) noexcept {
        // Unit quad VB/IB (20 B vertex, 6 uint16 indices)
        const AnalyticUnitQuadData q = MakeAnalyticUnitQuad();
        auto qvbR = dev.CreateBuffer({"gl_qvb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                      sizeof(q.vertices)});
        if (qvbR.IsOk()) quadVb = qvbR.Value();
        auto qibR = dev.CreateBuffer({"gl_qib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                      sizeof(q.indices)});
        if (qibR.IsOk()) quadIb = qibR.Value();
        auto fuboR = dev.CreateBuffer({"gl_fubo", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                       kAnalyticViewportUniformBytes});
        if (fuboR.IsOk()) frameUbo = fuboR.Value();
        auto auboR = dev.CreateBuffer({"gl_aubo", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                       kAnalyticFrameUniformBytes});
        if (auboR.IsOk()) analyticUbo = auboR.Value();
        if (!quadVb.IsValid() || !quadIb.IsValid() || !frameUbo.IsValid() || !analyticUbo.IsValid()) {
            snprintf(failBuf, failCap, "create_analytic_buffers");
            Destroy(dev);
            return false;
        }
        if (dev.WriteBuffer(quadVb, 0u,
                            Span<const u8>(reinterpret_cast<const u8*>(q.vertices.Data()), sizeof(q.vertices)))
                .IsErr() ||
            dev.WriteBuffer(quadIb, 0u,
                            Span<const u8>(reinterpret_cast<const u8*>(q.indices.Data()), sizeof(q.indices)))
                .IsErr()) {
            snprintf(failBuf, failCap, "upload_unit_quad");
            Destroy(dev);
            return false;
        }

        // 4x4 opaque white RGBA8 source texture
        TextureDesc stDesc{};
        stDesc.dimension = TextureDimension::Dim2D;
        stDesc.extent = {4u, 4u, 1u};
        stDesc.mipLevels = 1u;
        stDesc.format = Format::RGBA8Unorm;
        stDesc.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
        auto stR = dev.CreateTexture(stDesc);
        if (stR.IsErr()) {
            snprintf(failBuf, failCap, "create_src_tex");
            Destroy(dev);
            return false;
        }
        srcTex = stR.Value();
        u8 whitePx[4u * 4u * 4u];
        memset(whitePx, 0xFF, sizeof(whitePx));
        WebGL2TextureUpload up{};
        up.texture = srcTex;
        up.width = 4u;
        up.height = 4u;
        up.bytesPerRow = 16u;
        if (dev.WriteTexturePixels(up, Span<const u8>(whitePx, sizeof(whitePx))).IsErr()) {
            snprintf(failBuf, failCap, "upload_src_tex");
            Destroy(dev);
            return false;
        }
        auto svR = dev.CreateTextureView(srcTex, {});
        if (svR.IsOk()) srcView = svR.Value();
        auto ssR = dev.CreateSampler({});
        if (ssR.IsOk()) srcSamp = ssR.Value();
        if (!srcView.IsValid() || !srcSamp.IsValid()) {
            snprintf(failBuf, failCap, "create_src_view_samp");
            Destroy(dev);
            return false;
        }

        // Bind group layouts (group 0: srcTex/srcSamp, group 1: frameUbo, analyticUbo, curveTex, curveSamp)
        BindingLayoutEntry g0E[2]{};
        g0E[0] = {0u, BindingType::SampledTexture, ShaderStage::Fragment, 1u};
        g0E[1] = {1u, BindingType::Sampler, ShaderStage::Fragment, 1u};
        auto bgl0R = dev.CreateBindGroupLayout({"gl_bgl0", 0u, Span<const BindingLayoutEntry>(g0E, 2u)});
        if (bgl0R.IsOk()) bgl0 = bgl0R.Value();

        BindingLayoutEntry g1E[4]{};
        g1E[0] = {0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u};
        g1E[1] = {1u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u};
        g1E[2] = {2u, BindingType::SampledTexture, ShaderStage::Vertex, 1u};
        g1E[3] = {3u, BindingType::Sampler, ShaderStage::Vertex, 1u};
        auto bgl1R = dev.CreateBindGroupLayout({"gl_bgl1", 1u, Span<const BindingLayoutEntry>(g1E, 4u)});
        if (bgl1R.IsOk()) bgl1 = bgl1R.Value();
        if (!bgl0.IsValid() || !bgl1.IsValid()) {
            snprintf(failBuf, failCap, "create_bgl");
            Destroy(dev);
            return false;
        }

        const BindGroupLayoutHandle bgls[2] = {bgl0, bgl1};
        auto plR = dev.CreatePipelineLayout({"gl_pl", Span<const BindGroupLayoutHandle>(bgls, 2u)});
        if (plR.IsErr()) {
            snprintf(failBuf, failCap, "create_pl");
            Destroy(dev);
            return false;
        }
        pipeLayout = plR.Value();

        BindGroupEntry bg0E[2]{};
        bg0E[0] = {0u, BindGroupResource::FromTextureView(srcView)};
        bg0E[1] = {1u, BindGroupResource::FromSampler(srcSamp)};
        auto bg0R = dev.CreateBindGroup({"gl_bg0", bgl0, Span<const BindGroupEntry>(bg0E, 2u)});
        if (bg0R.IsErr()) {
            snprintf(failBuf, failCap, "create_bg0");
            Destroy(dev);
            return false;
        }
        bg0 = bg0R.Value();

        // Shaders compiled from real engine/vfx/analytic/shaders/particle_analytic_quad.slang!
        using namespace nova::vfx::e2e::shaders;
        ShaderModuleDesc vsD{StringView("analyticVs"), ShaderStage::Vertex, StringView("main"),
                             StringView(kAnalyticQuadVsGlsl, strlen(kAnalyticQuadVsGlsl))};
        ShaderModuleDesc fsAD{StringView("analyticFsAlpha"), ShaderStage::Fragment, StringView("main"),
                              StringView(kAnalyticQuadFsGlsl, strlen(kAnalyticQuadFsGlsl))};
        ShaderModuleDesc fsDD{StringView("analyticFsDiag"), ShaderStage::Fragment, StringView("main"),
                              StringView(kAnalyticDiagFsGlsl, strlen(kAnalyticDiagFsGlsl))};
        auto vsR = dev.CreateShaderModule(vsD);
        if (vsR.IsOk()) vs = vsR.Value();
        auto fsAR = dev.CreateShaderModule(fsAD);
        if (fsAR.IsOk()) fsAlpha = fsAR.Value();
        auto fsDR = dev.CreateShaderModule(fsDD);
        if (fsDR.IsOk()) fsDiag = fsDR.Value();
        if (!vs.IsValid() || !fsAlpha.IsValid() || !fsDiag.IsValid()) {
            snprintf(failBuf, failCap, "create_shader_modules:%.*s",
                     static_cast<int>(dev.LastDiagnostic().Size()), dev.LastDiagnostic().Data());
            Destroy(dev);
            return false;
        }

        // Explicit PipelineProgramDesc mapping exact SPIRV-Cross UBOs & combined samplers!
        PipelineUniformBlockMapping ubos[2]{};
        ubos[0].group = 1u;
        ubos[0].binding = 0u;
        ubos[0].bindingPoint = 0u;
        ubos[0].visibility = ShaderStage::Vertex;
        ubos[0].byteSize = 32u;
        ubos[0].aliases[0] = {ShaderStage::Vertex, StringView("ViewportParams_std140"), false};
        ubos[0].aliasCount = 1u;

        ubos[1].group = 1u;
        ubos[1].binding = 1u;
        ubos[1].bindingPoint = 1u;
        ubos[1].visibility = ShaderStage::Vertex;
        ubos[1].byteSize = 128u;
        ubos[1].aliases[0] = {ShaderStage::Vertex, StringView("AnalyticFrameUniforms_std140"), false};
        ubos[1].aliasCount = 1u;

        PipelineCombinedSamplerMapping alphaSamps[2]{};
        alphaSamps[0].imageGroup = 0u;
        alphaSamps[0].imageBinding = 0u;
        alphaSamps[0].samplerGroup = 0u;
        alphaSamps[0].samplerBinding = 1u;
        alphaSamps[0].textureUnit = 0u;
        alphaSamps[0].visibility = ShaderStage::Fragment;
        alphaSamps[0].aliases[0] = {ShaderStage::Fragment, StringView("SPIRV_Cross_CombinedsrcTexsrcSamp"), false};
        alphaSamps[0].aliasCount = 1u;

        alphaSamps[1].imageGroup = 1u;
        alphaSamps[1].imageBinding = 2u;
        alphaSamps[1].samplerGroup = 1u;
        alphaSamps[1].samplerBinding = 3u;
        alphaSamps[1].textureUnit = 1u;
        alphaSamps[1].visibility = ShaderStage::Vertex;
        alphaSamps[1].aliases[0] = {ShaderStage::Vertex, StringView("SPIRV_Cross_CombinedcurveTexcurveSamp"), false};
        alphaSamps[1].aliasCount = 1u;

        PipelineProgramDesc alphaProg{};
        alphaProg.targetBackend = BackendType::WebGL2;
        alphaProg.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
        alphaProg.uniformBlocks = Span<const PipelineUniformBlockMapping>(ubos, 2u);
        alphaProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(alphaSamps, 2u);

        PipelineProgramDesc diagProg{};
        diagProg.targetBackend = BackendType::WebGL2;
        diagProg.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
        diagProg.uniformBlocks = Span<const PipelineUniformBlockMapping>(ubos, 2u);
        diagProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(&alphaSamps[1], 1u);

        const AnalyticDualStreamLayoutSpec dualLayout = MakeAnalyticDualStreamLayout(true);

        ColorTargetState ctAlpha{};
        ctAlpha.format = Format::RGBA8Unorm;
        ctAlpha.blend.enabled = true;
        ctAlpha.blend.color = {BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};
        ctAlpha.blend.alpha = {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};

        RenderPipelineDesc rpAlpha{};
        rpAlpha.label = StringView("VfxAnalytic.QuadAlpha");
        rpAlpha.layout = pipeLayout;
        rpAlpha.vertexShader = vs;
        rpAlpha.fragmentShader = fsAlpha;
        rpAlpha.vertexLayout = dualLayout.Desc();
        rpAlpha.primitive.topology = PrimitiveTopology::TriangleList;
        rpAlpha.primitive.cullMode = CullMode::None;
        rpAlpha.colorTargets = Span<const ColorTargetState>(&ctAlpha, 1u);
        rpAlpha.programDesc = &alphaProg;
        auto psoAR = dev.CreateRenderPipeline(rpAlpha);
        if (psoAR.IsErr()) {
            snprintf(failBuf, failCap, "create_pso_alpha:%.*s",
                     static_cast<int>(dev.LastDiagnostic().Size()), dev.LastDiagnostic().Data());
            Destroy(dev);
            return false;
        }
        psoAlpha = psoAR.Value();

        ColorTargetState ctDiag{};
        ctDiag.format = Format::RGBA8Unorm;
        ctDiag.blend.enabled = false;

        RenderPipelineDesc rpDiag = rpAlpha;
        rpDiag.label = StringView("VfxAnalytic.QuadDiagnostic");
        rpDiag.fragmentShader = fsDiag;
        rpDiag.colorTargets = Span<const ColorTargetState>(&ctDiag, 1u);
        rpDiag.programDesc = &diagProg;
        auto psoDR = dev.CreateRenderPipeline(rpDiag);
        if (psoDR.IsErr()) {
            snprintf(failBuf, failCap, "create_pso_diag:%.*s",
                     static_cast<int>(dev.LastDiagnostic().Size()), dev.LastDiagnostic().Data());
            Destroy(dev);
            return false;
        }
        psoDiag = psoDR.Value();
        return true;
    }

    void Destroy(WebGL2Device& dev) noexcept {
        if (psoDiag.IsValid()) { (void)dev.DestroyRenderPipeline(psoDiag); psoDiag = {}; }
        if (psoAlpha.IsValid()) { (void)dev.DestroyRenderPipeline(psoAlpha); psoAlpha = {}; }
        if (fsDiag.IsValid()) { (void)dev.DestroyShaderModule(fsDiag); fsDiag = {}; }
        if (fsAlpha.IsValid()) { (void)dev.DestroyShaderModule(fsAlpha); fsAlpha = {}; }
        if (vs.IsValid()) { (void)dev.DestroyShaderModule(vs); vs = {}; }
        if (bg0.IsValid()) { (void)dev.DestroyBindGroup(bg0); bg0 = {}; }
        if (pipeLayout.IsValid()) { (void)dev.DestroyPipelineLayout(pipeLayout); pipeLayout = {}; }
        if (bgl1.IsValid()) { (void)dev.DestroyBindGroupLayout(bgl1); bgl1 = {}; }
        if (bgl0.IsValid()) { (void)dev.DestroyBindGroupLayout(bgl0); bgl0 = {}; }
        if (srcSamp.IsValid()) { (void)dev.DestroySampler(srcSamp); srcSamp = {}; }
        if (srcView.IsValid()) { (void)dev.DestroyTextureView(srcView); srcView = {}; }
        if (srcTex.IsValid()) { (void)dev.DestroyTexture(srcTex); srcTex = {}; }
        if (analyticUbo.IsValid()) { (void)dev.DestroyBuffer(analyticUbo); analyticUbo = {}; }
        if (frameUbo.IsValid()) { (void)dev.DestroyBuffer(frameUbo); frameUbo = {}; }
        if (quadIb.IsValid()) { (void)dev.DestroyBuffer(quadIb); quadIb = {}; }
        if (quadVb.IsValid()) { (void)dev.DestroyBuffer(quadVb); quadVb = {}; }
    }
};

struct AnalyticRunMetrics {
    bool ok = false;
    u64 haloStep45Hash = 0u;
    u64 diagDelta4Hash = 0u;
    u8 haloAlpha15 = 0u;
    u8 haloAlpha44 = 0u;
    u8 haloAlpha45 = 0u;
    u8 haloAlpha46 = 0u;
    u32 haloRedrawDiff = 999u;
    u64 haloInitBirthBytes = 0u;
    u64 haloTimeOnlyBirthBytes = 999u;
    u64 diagInitBirthBytes = 0u;
    u64 diagTimeOnlyBirthBytes = 999u;
    u8 diagDelta4Rgba[4]{};
    float diagDecodedX[4]{};
    float diagDecodedY[4]{};
    double timeOnlyP50Us = 0.0;
    double timeOnlyP95Us = 0.0;
    double timeOnlyMaxUs = 0.0;
};

AnalyticRunMetrics RunAnalyticSuiteOnDevice(WebGL2Device& dev, AllocatorContext alloc, bool saveCaptures,
                                            bool runPerf, char* failBuf, size_t failCap) noexcept {
    AnalyticRunMetrics m{};
    AnalyticGlPipelineSet pipes{};
    if (!pipes.Init(dev, failBuf, failCap)) {
        return m;
    }

    // Create 128x128 RGBA8 offscreen FBO texture
    static constexpr u32 kW = 128u;
    static constexpr u32 kH = 128u;
    static constexpr size_t kRgbaBytes = kW * kH * 4u;
    TextureDesc rtDesc{};
    rtDesc.dimension = TextureDimension::Dim2D;
    rtDesc.extent = {kW, kH, 1u};
    rtDesc.mipLevels = 1u;
    rtDesc.format = Format::RGBA8Unorm;
    rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    auto rtRes = dev.CreateTexture(rtDesc);
    if (rtRes.IsErr()) {
        snprintf(failBuf, failCap, "create_analytic_rt");
        pipes.Destroy(dev);
        return m;
    }
    const TextureHandle rtTex = rtRes.Value();
    auto rtvRes = dev.CreateTextureView(rtTex, {});
    if (rtvRes.IsErr()) {
        snprintf(failBuf, failCap, "create_analytic_rtv");
        (void)dev.DestroyTexture(rtTex);
        pipes.Destroy(dev);
        return m;
    }
    const TextureViewHandle rtView = rtvRes.Value();

    ViewportParamsStd140 vp{};
    vp.viewport[0] = 2.0f / static_cast<float>(kW);
    vp.viewport[1] = 0.0f;
    vp.viewport[2] = -1.0f;
    vp.viewport[3] = 0.0f;
    vp.viewportY[0] = 0.0f;
    vp.viewportY[1] = 2.0f / static_cast<float>(kH);
    vp.viewportY[2] = -1.0f;
    vp.viewportY[3] = 0.0f;
    if (dev.WriteBuffer(pipes.frameUbo, 0u, Span<const u8>(reinterpret_cast<const u8*>(&vp), sizeof(vp))).IsErr()) {
        snprintf(failBuf, failCap, "write_frame_ubo");
        (void)dev.DestroyTextureView(rtView);
        (void)dev.DestroyTexture(rtTex);
        pipes.Destroy(dev);
        return m;
    }

    auto uploadCurveTex = [&](const AnalyticCurvePage& page, TextureHandle& outTex, TextureViewHandle& outView,
                              SamplerHandle& outSamp, BindGroupHandle& outBg1) -> bool {
        outTex = {};
        outView = {};
        outSamp = {};
        outBg1 = {};
        auto cleanupPartial = [&]() noexcept {
            if (outBg1.IsValid()) { (void)dev.DestroyBindGroup(outBg1); outBg1 = {}; }
            if (outSamp.IsValid()) { (void)dev.DestroySampler(outSamp); outSamp = {}; }
            if (outView.IsValid()) { (void)dev.DestroyTextureView(outView); outView = {}; }
            if (outTex.IsValid()) { (void)dev.DestroyTexture(outTex); outTex = {}; }
        };
        auto ctR = dev.CreateTexture(page.MakeTextureDesc());
        if (ctR.IsErr()) return false;
        outTex = ctR.Value();
        WebGL2TextureUpload cup{};
        cup.texture = outTex;
        cup.width = kAnalyticCurveTableWidth;
        cup.height = page.Height();
        cup.bytesPerRow = kAnalyticCurveTableWidth * sizeof(float);
        if (dev.WriteTexturePixels(cup, page.RawBytes()).IsErr()) {
            cleanupPartial();
            return false;
        }
        auto cvR = dev.CreateTextureView(outTex, {});
        if (cvR.IsOk()) outView = cvR.Value();
        auto csR = dev.CreateSampler(page.MakeSamplerDesc());
        if (csR.IsOk()) outSamp = csR.Value();
        if (!outView.IsValid() || !outSamp.IsValid()) {
            cleanupPartial();
            return false;
        }
        BindGroupEntry e[4]{};
        e[0] = {0u, BindGroupResource::FromBuffer(pipes.frameUbo, 0u, kAnalyticViewportUniformBytes)};
        e[1] = {1u, BindGroupResource::FromBuffer(pipes.analyticUbo, 0u, kAnalyticFrameUniformBytes)};
        e[2] = {2u, BindGroupResource::FromTextureView(outView)};
        e[3] = {3u, BindGroupResource::FromSampler(outSamp)};
        auto bgR = dev.CreateBindGroup({"gl_bg1", pipes.bgl1, Span<const BindGroupEntry>(e, 4u)});
        if (bgR.IsErr()) {
            cleanupPartial();
            return false;
        }
        outBg1 = bgR.Value();
        return true;
    };

    auto drawOne = [&](RenderPipelineHandle pso, BindGroupHandle bg1, BufferHandle birthBuf,
                       const AnalyticFrameUniforms& u, Array<u8>& outPx, double* outDrawUs = nullptr) -> bool {
        const double t0 =
#ifdef __EMSCRIPTEN__
            emscripten_get_now() * 1000.0;
#else
            0.0;
#endif
        if (dev.WriteBuffer(pipes.analyticUbo, 0u, Span<const u8>(reinterpret_cast<const u8*>(&u), sizeof(u))).IsErr()) {
            return false;
        }
        CommandEncoder enc;
        if (enc.Initialize(dev, alloc).IsErr()) return false;
        RenderPassColorAttachment att{};
        att.view = rtView;
        att.loadOp = LoadOp::Clear;
        att.storeOp = StoreOp::Store;
        att.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        if (enc.BeginRenderPass({"gl_analytic", Span<const RenderPassColorAttachment>(&att, 1u)}).IsErr() ||
            enc.SetViewport(ViewportRect{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f}).IsErr() ||
            enc.SetScissor(Rect2D{0, 0, kW, kH}).IsErr() || enc.SetPipeline(pso).IsErr() ||
            enc.SetBindGroup(0u, pipes.bg0).IsErr() || enc.SetBindGroup(1u, bg1).IsErr() ||
            enc.SetVertexBuffer(0u, pipes.quadVb, 0u).IsErr() || enc.SetVertexBuffer(1u, birthBuf, 0u).IsErr() ||
            enc.SetIndexBuffer(pipes.quadIb, IndexFormat::Uint16, 0u).IsErr() ||
            enc.DrawIndexed(6u, 1u, 0u, 0, 0u).IsErr() || enc.EndRenderPass().IsErr()) {
            return false;
        }
        auto cb = enc.Finish();
        if (cb.IsErr()) return false;
        auto tok = dev.Submit(cb.Value());
        if (tok.IsErr() || dev.WaitIdle().IsErr()) return false;
        const double t1 =
#ifdef __EMSCRIPTEN__
            emscripten_get_now() * 1000.0;
#else
            0.0;
#endif
        if (outDrawUs) *outDrawUs = t1 - t0;
        outPx.Clear();
        if (!outPx.Reserve(kRgbaBytes)) return false;
        for (size_t i = 0u; i < kRgbaBytes; ++i) {
            if (!outPx.TryPushBack(0u)) return false;
        }
        return dev.ReadTextureRGBA8TopLeft(rtTex, 0u, Span<u8>(outPx.Data(), kRgbaBytes)).IsOk();
    };

    bool suiteOk = true;

    // ---- Test 1: V01 Node 10 Halo (constant birth page + time-only redraw at steps 15, 44, 45, 46) ----
    if (suiteOk) {
        TextureHandle cTex{};
        TextureViewHandle cView{};
        SamplerHandle cSamp{};
        BindGroupHandle bg1{};
        BufferHandle birthBuf{};

        AnalyticEmitterConfig hCfg{};
        hCfg.emitterId = 10u;
        hCfg.instanceSeed = 424242u;
        hCfg.maxParticles = 4u;
        hCfg.stepHz = 120u;
        AnalyticParticleEmitter halo;
        if (halo.Initialize(alloc, hCfg).IsErr()) {
            snprintf(failBuf, failCap, "halo_init");
            suiteOk = false;
        }
        if (suiteOk) {
            const AnalyticCurveKey alphaKeys[3] = {
                {0.0f, 0.0f, false},
                {0.5f, 1.0f, false},
                {1.0f, 0.0f, false},
            };
            if (halo.CurvePage().SetConstantRow(kCurveRowVelX, 0.0f).IsErr() ||
                halo.CurvePage().SetConstantRow(kCurveRowVelY, 0.0f).IsErr() ||
                halo.CurvePage().BakeAndSetRow(kCurveRowAlpha, Span<const AnalyticCurveKey>(alphaKeys, 3u)).IsErr()) {
                snprintf(failBuf, failCap, "halo_curves");
                suiteOk = false;
            }
        }
        if (suiteOk) {
            halo.CurvePage().FinalizeDigest();
            if (!uploadCurveTex(halo.CurvePage(), cTex, cView, cSamp, bg1)) {
                snprintf(failBuf, failCap, "halo_upload_curve_tex");
                suiteOk = false;
            }
        }
        if (suiteOk) {
            auto birthBufR = dev.CreateBuffer({"gl_halo_birth", BufferUsage::Vertex | BufferUsage::CopyDst,
                                               MemoryType::CPUToGPU, 4u * kAnalyticBirthRecordBytes});
            if (birthBufR.IsErr()) {
                snprintf(failBuf, failCap, "halo_birth_buf");
                suiteOk = false;
            } else {
                birthBuf = birthBufR.Value();
            }
        }
        u32 pageIdx = 0u;
        if (suiteOk) {
            auto pageRes = halo.BirthPool().RegisterPhysicalPage(birthBuf, 4u * kAnalyticBirthRecordBytes);
            if (pageRes.IsErr()) {
                snprintf(failBuf, failCap, "halo_register_page");
                suiteOk = false;
            } else {
                pageIdx = pageRes.Value();
            }
        }

        AnalyticUploadPlan upPlan(alloc);
        if (suiteOk) {
            AnalyticBirthRecord rec{};
            rec.posX = 64.0f;
            rec.posY = 64.0f;
            rec.sizeX = 48.0f;
            rec.sizeY = 48.0f;
            rec.baseAngularVel = 2.0f;
            rec.lifetimeSec = 0.75f;
            rec.initialColorRGBA = 0xFFFFFFFFu;
            u32 slot = 0u;
            u64 seq = 0u;
            if (halo.AdvanceToStep(0u).IsErr() ||
                halo.BirthPool().TrySpawn(rec, 0u, 90u, slot, seq).IsErr() ||
                halo.BirthPool().PlanIncrementalUpload(pageIdx, halo.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsErr()) {
                snprintf(failBuf, failCap, "halo_spawn_plan");
                suiteOk = false;
            } else {
                m.haloInitBirthBytes = upPlan.totalUploadBytes;
                if (halo.BirthPool().ExecuteUploadToDevice(dev, upPlan, 0u).IsErr() ||
                    halo.BirthPool().CommitUploadedVersions(upPlan, 1u).IsErr()) {
                    snprintf(failBuf, failCap, "halo_initial_upload");
                    suiteOk = false;
                }
            }
        }

        if (suiteOk) {
            m.haloTimeOnlyBirthBytes = 0u;
            const u64 steps[4] = {15u, 44u, 45u, 46u};
            Array<u8> px(alloc);
            Array<u8> px45A(alloc);
            Array<u8> px45B(alloc);
            const size_t centerOff = (64u * kW + 64u) * 4u;

            for (u32 i = 0u; suiteOk && i < 4u; ++i) {
                if (halo.AdvanceToStep(steps[i]).IsErr() ||
                    halo.BirthPool().PlanIncrementalUpload(pageIdx, halo.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsErr()) {
                    snprintf(failBuf, failCap, "halo_step_plan_%u", static_cast<unsigned>(steps[i]));
                    suiteOk = false;
                    break;
                }
                m.haloTimeOnlyBirthBytes += upPlan.totalUploadBytes; // MUST stay 0!
                const AnalyticFrameUniforms u = halo.BuildFrameUniforms(Mat3::Identity());
                if (!drawOne(pipes.psoAlpha, bg1, birthBuf, u, px)) {
                    snprintf(failBuf, failCap, "halo_draw_step_%u", static_cast<unsigned>(steps[i]));
                    suiteOk = false;
                    break;
                }
                const u8 rVal = px[centerOff + 0u]; // RGB = white * srcAlpha over black -> equals round(255 * alpha)!
                if (i == 0u) m.haloAlpha15 = rVal;
                if (i == 1u) m.haloAlpha44 = rVal;
                if (i == 2u) {
                    m.haloAlpha45 = rVal;
                    px45A.Clear();
                    if (!px45A.Reserve(kRgbaBytes)) {
                        snprintf(failBuf, failCap, "halo_px45_reserve");
                        suiteOk = false;
                        break;
                    }
                    for (size_t k = 0u; k < kRgbaBytes; ++k) {
                        if (!px45A.TryPushBack(px[k])) {
                            snprintf(failBuf, failCap, "halo_px45_copy");
                            suiteOk = false;
                            break;
                        }
                    }
                    if (!suiteOk) break;
                    m.haloStep45Hash = Hash64(px.Data(), kRgbaBytes, 0u);
                    if (saveCaptures) {
                        StoreRgba8Png(alloc, 0u, kW, kH, px.Data());
                    }
                    // Check rotation 0.75 rad at step 45:
                    // At 0.75 rad (~43 deg), axis-aligned corner (64+22, 64+22) is OUTSIDE rotated 48x48 square (distance from axis ~31 > 24)!
                    // While rotated tip (64 + 28, 64) is INSIDE rotated square (extends to 24*sqrt(2) ~= 33.9 along X)!
                    const size_t unrotCornerOff = (86u * kW + 86u) * 4u;
                    const size_t rotTipOff = (64u * kW + 92u) * 4u;
                    if (px[unrotCornerOff + 0u] > 10u || px[rotTipOff + 0u] < 240u) {
                        snprintf(failBuf, failCap, "halo_step45_rotation_check(corner=%u,tip=%u)",
                                 px[unrotCornerOff + 0u], px[rotTipOff + 0u]);
                        suiteOk = false;
                        break;
                    }
                    // 0-substep time-only redraw of step 45 -> MUST have 0 pixel diff & 0 birth upload bytes!
                    if (halo.BirthPool().PlanIncrementalUpload(pageIdx, halo.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsErr()) {
                        snprintf(failBuf, failCap, "halo_redraw_plan");
                        suiteOk = false;
                        break;
                    }
                    m.haloTimeOnlyBirthBytes += upPlan.totalUploadBytes;
                    if (!drawOne(pipes.psoAlpha, bg1, birthBuf, u, px45B)) {
                        snprintf(failBuf, failCap, "halo_redraw_step45");
                        suiteOk = false;
                        break;
                    }
                    m.haloRedrawDiff = CountDiffPixels(px45A.Data(), px45B.Data(), kRgbaBytes);

                    // Timed time-only UBO redraw benchmark at step 45 (5 warmup + 25 timed frames, 0 B birth upload!)
                    if (runPerf) {
                        static constexpr u32 kWarm = 5u;
                        static constexpr u32 kIters = 25u;
                        double times[kIters]{};
                        for (u32 it = 0u; it < kWarm + kIters; ++it) {
                            double dtUs = 0.0;
                            if (!drawOne(pipes.psoAlpha, bg1, birthBuf, u, px, &dtUs)) {
                                snprintf(failBuf, failCap, "halo_perf_draw");
                                suiteOk = false;
                                break;
                            }
                            if (it >= kWarm) {
                                times[it - kWarm] = dtUs;
                            }
                        }
                        if (!suiteOk) break;
                        SortDoubles(times, kIters);
                        m.timeOnlyP50Us = times[kIters / 2u];
                        m.timeOnlyP95Us = times[(kIters * 95u) / 100u];
                        m.timeOnlyMaxUs = times[kIters - 1u];
                    }
                }
                if (i == 3u) m.haloAlpha46 = rVal;
            }
        }

        (void)dev.WaitIdle();
        if (birthBuf.IsValid()) (void)dev.DestroyBuffer(birthBuf);
        if (bg1.IsValid()) (void)dev.DestroyBindGroup(bg1);
        if (cSamp.IsValid()) (void)dev.DestroySampler(cSamp);
        if (cView.IsValid()) (void)dev.DestroyTextureView(cView);
        if (cTex.IsValid()) (void)dev.DestroyTexture(cTex);
    }

    // ---- Test 2: Analytic 32-bit wraparound (0xFFFFFFFE -> 0x00000005) + GPU Diagnostic RGBA8 Readback ----
    if (suiteOk) {
        TextureHandle cTex{};
        TextureViewHandle cView{};
        SamplerHandle cSamp{};
        BindGroupHandle bg1{};
        BufferHandle birthBuf{};

        AnalyticEmitterConfig wCfg{};
        wCfg.emitterId = 7u;
        wCfg.instanceSeed = 1u;
        wCfg.maxParticles = 4u;
        wCfg.stepHz = 4u; // 0.25s
        wCfg.acceleration = Vec2(0.0f, 4.0f);
        AnalyticParticleEmitter em;
        if (em.Initialize(alloc, wCfg).IsErr()) {
            snprintf(failBuf, failCap, "wrap_init");
            suiteOk = false;
        }
        if (suiteOk) {
            const AnalyticCurveKey velXKeys[2] = {{0.0f, 0.0f, false}, {1.0f, 4.0f, false}};
            const AnalyticCurveKey alphaKeys[3] = {{0.0f, 0.25f, false}, {0.5f, 1.0f, true}, {1.0f, 1.0f, false}};
            if (em.CurvePage().BakeAndSetRow(kCurveRowVelX, Span<const AnalyticCurveKey>(velXKeys, 2u)).IsErr() ||
                em.CurvePage().SetConstantRow(kCurveRowVelY, 0.0f).IsErr() ||
                em.CurvePage().BakeAndSetRow(kCurveRowAlpha, Span<const AnalyticCurveKey>(alphaKeys, 3u)).IsErr()) {
                snprintf(failBuf, failCap, "wrap_curves");
                suiteOk = false;
            }
        }
        if (suiteOk) {
            em.CurvePage().FinalizeDigest();
            if (!uploadCurveTex(em.CurvePage(), cTex, cView, cSamp, bg1)) {
                snprintf(failBuf, failCap, "wrap_upload_curve");
                suiteOk = false;
            }
        }
        if (suiteOk) {
            auto birthBufR = dev.CreateBuffer({"gl_wrap_birth", BufferUsage::Vertex | BufferUsage::CopyDst,
                                               MemoryType::CPUToGPU, 4u * kAnalyticBirthRecordBytes});
            if (birthBufR.IsErr()) {
                snprintf(failBuf, failCap, "wrap_birth_buf");
                suiteOk = false;
            } else {
                birthBuf = birthBufR.Value();
            }
        }
        u32 pageIdx = 0u;
        if (suiteOk) {
            auto pageRes = em.BirthPool().RegisterPhysicalPage(birthBuf, 4u * kAnalyticBirthRecordBytes);
            if (pageRes.IsErr()) {
                snprintf(failBuf, failCap, "wrap_register_page");
                suiteOk = false;
            } else {
                pageIdx = pageRes.Value();
            }
        }

        const u64 birthStep = UINT64_C(0xFFFFFFFE);
        AnalyticUploadPlan upPlan(alloc);
        if (suiteOk) {
            AnalyticBirthRecord rec{};
            rec.posX = 10.0f;
            rec.posY = 20.0f;
            rec.velX = 3.0f;
            rec.velY = -2.0f;
            rec.sizeX = 16.0f;
            rec.sizeY = 16.0f;
            rec.lifetimeSec = 2.0f;
            rec.initialColorRGBA = 0xFFFFFFFFu;
            u32 slot = 0u;
            u64 seq = 0u;
            if (em.AdvanceToStep(birthStep).IsErr() ||
                em.BirthPool().TrySpawn(rec, birthStep, 8u, slot, seq).IsErr() ||
                em.BirthPool().PlanIncrementalUpload(pageIdx, em.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsErr()) {
                snprintf(failBuf, failCap, "wrap_spawn_plan");
                suiteOk = false;
            } else {
                m.diagInitBirthBytes = upPlan.totalUploadBytes;
                if (em.BirthPool().ExecuteUploadToDevice(dev, upPlan, 0u).IsErr() ||
                    em.BirthPool().CommitUploadedVersions(upPlan, 1u).IsErr()) {
                    snprintf(failBuf, failCap, "wrap_initial_upload");
                    suiteOk = false;
                }
            }
        }

        if (suiteOk) {
            m.diagTimeOnlyBirthBytes = 0u;
            const u64 deltas[4] = {0u, 2u, 4u, 7u};
            const float expX[4] = {10.0f, 11.75f, 14.0f, 18.3125f};
            const float expY[4] = {20.0f, 19.5f, 20.0f, 22.625f};
            Array<u8> px(alloc);

            for (u32 i = 0u; i < 4u; ++i) {
                if (em.AdvanceToStep(birthStep + deltas[i]).IsErr() ||
                    em.BirthPool().PlanIncrementalUpload(pageIdx, em.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsErr()) {
                    snprintf(failBuf, failCap, "wrap_step_plan_%u", static_cast<unsigned>(deltas[i]));
                    suiteOk = false;
                    break;
                }
                m.diagTimeOnlyBirthBytes += upPlan.totalUploadBytes; // MUST be 0!
                const AnalyticFrameUniforms u = em.BuildFrameUniforms(Mat3::Identity());
                if (!drawOne(pipes.psoDiag, bg1, birthBuf, u, px)) {
                    snprintf(failBuf, failCap, "wrap_draw_delta_%u", static_cast<unsigned>(deltas[i]));
                    suiteOk = false;
                    break;
                }
                const u32 sx = static_cast<u32>(expX[i] + 0.5f);
                const u32 sy = static_cast<u32>(expY[i] + 0.5f);
                const size_t off = (static_cast<size_t>(sy) * kW + sx) * 4u;
                const u32 qx = static_cast<u32>(px[off + 0u]) | (static_cast<u32>(px[off + 1u]) << 8u);
                const u32 qy = static_cast<u32>(px[off + 2u]) | (static_cast<u32>(px[off + 3u]) << 8u);
                m.diagDecodedX[i] = static_cast<float>(qx) / 16.0f;
                m.diagDecodedY[i] = static_cast<float>(qy) / 16.0f;
                if (fabsf(m.diagDecodedX[i] - expX[i]) > 0.0626f || fabsf(m.diagDecodedY[i] - expY[i]) > 0.0626f) {
                    snprintf(failBuf, failCap, "wrap_diag_mismatch_d%u(got=%.4f,%.4f exp=%.4f,%.4f)",
                             static_cast<unsigned>(deltas[i]), static_cast<double>(m.diagDecodedX[i]),
                             static_cast<double>(m.diagDecodedY[i]), static_cast<double>(expX[i]),
                             static_cast<double>(expY[i]));
                    suiteOk = false;
                    break;
                }
                if (deltas[i] == 4u) {
                    m.diagDelta4Rgba[0] = px[off + 0u];
                    m.diagDelta4Rgba[1] = px[off + 1u];
                    m.diagDelta4Rgba[2] = px[off + 2u];
                    m.diagDelta4Rgba[3] = px[off + 3u];
                    m.diagDelta4Hash = Hash64(px.Data(), kRgbaBytes, 0u);
                    if (saveCaptures) {
                        StoreRgba8Png(alloc, 1u, kW, kH, px.Data());
                    }
                }
            }
        }

        (void)dev.WaitIdle();
        if (birthBuf.IsValid()) (void)dev.DestroyBuffer(birthBuf);
        if (bg1.IsValid()) (void)dev.DestroyBindGroup(bg1);
        if (cSamp.IsValid()) (void)dev.DestroySampler(cSamp);
        if (cView.IsValid()) (void)dev.DestroyTextureView(cView);
        if (cTex.IsValid()) (void)dev.DestroyTexture(cTex);
    }

    (void)dev.WaitIdle();
    (void)dev.DestroyTextureView(rtView);
    (void)dev.DestroyTexture(rtTex);
    pipes.Destroy(dev);

    if (!suiteOk) {
        return m;
    }

    // Final invariant verification
    const bool haloAlphaOk = (m.haloAlpha15 >= 83u && m.haloAlpha15 <= 87u) &&
                             (m.haloAlpha44 >= 247u && m.haloAlpha44 <= 251u) && (m.haloAlpha45 == 255u) &&
                             (m.haloAlpha46 == m.haloAlpha44) && (m.haloRedrawDiff == 0u) &&
                             (m.haloInitBirthBytes == 64u) && (m.haloTimeOnlyBirthBytes == 0u);
    const bool diagOk = (m.diagInitBirthBytes == 64u) && (m.diagTimeOnlyBirthBytes == 0u) &&
                        (m.diagDelta4Rgba[0] == 224u && m.diagDelta4Rgba[1] == 0u &&
                         m.diagDelta4Rgba[2] == 64u && m.diagDelta4Rgba[3] == 1u);
    if (!haloAlphaOk) {
        snprintf(failBuf, failCap, "halo_alpha_or_upload_fail(a15=%u,a44=%u,a45=%u,a46=%u,rdiff=%u,ib=%llu,tb=%llu)",
                 m.haloAlpha15, m.haloAlpha44, m.haloAlpha45, m.haloAlpha46, m.haloRedrawDiff,
                 static_cast<unsigned long long>(m.haloInitBirthBytes),
                 static_cast<unsigned long long>(m.haloTimeOnlyBirthBytes));
        return m;
    }
    if (!diagOk) {
        snprintf(failBuf, failCap, "diag_rgba_or_upload_fail(rgba=%u,%u,%u,%u,ib=%llu,tb=%llu)", m.diagDelta4Rgba[0],
                 m.diagDelta4Rgba[1], m.diagDelta4Rgba[2], m.diagDelta4Rgba[3],
                 static_cast<unsigned long long>(m.diagInitBirthBytes),
                 static_cast<unsigned long long>(m.diagTimeOnlyBirthBytes));
        return m;
    }
    m.ok = true;
    return m;
}

bool RunV07TrailOnWebGL2(WebGL2Device& dev, AllocatorContext alloc, u32& outMainGap, u32& outHalfGap,
                         u32& outReuseGap, char* failBuf, size_t failCap) noexcept {
    BindGroupLayoutHandle bgl{};
    PipelineLayoutHandle pl{};
    ShaderModuleHandle vs{};
    ShaderModuleHandle fs{};
    BufferHandle ubo{};
    BindGroupHandle bg{};
    RenderPipelineHandle pso{};

    auto cleanupPipeline = [&]() noexcept {
        (void)dev.WaitIdle();
        if (pso.IsValid()) { (void)dev.DestroyRenderPipeline(pso); pso = {}; }
        if (bg.IsValid()) { (void)dev.DestroyBindGroup(bg); bg = {}; }
        if (ubo.IsValid()) { (void)dev.DestroyBuffer(ubo); ubo = {}; }
        if (fs.IsValid()) { (void)dev.DestroyShaderModule(fs); fs = {}; }
        if (vs.IsValid()) { (void)dev.DestroyShaderModule(vs); vs = {}; }
        if (pl.IsValid()) { (void)dev.DestroyPipelineLayout(pl); pl = {}; }
        if (bgl.IsValid()) { (void)dev.DestroyBindGroupLayout(bgl); bgl = {}; }
    };

    // Build trail pipeline
    BindingLayoutEntry e0[1] = {{0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u}};
    auto bglR = dev.CreateBindGroupLayout({"gl_tr_bgl", 0u, Span<const BindingLayoutEntry>(e0, 1u)});
    if (bglR.IsErr()) {
        snprintf(failBuf, failCap, "tr_bgl");
        cleanupPipeline();
        return false;
    }
    bgl = bglR.Value();
    const BindGroupLayoutHandle bglA[1] = {bgl};
    auto plR = dev.CreatePipelineLayout({"gl_tr_pl", Span<const BindGroupLayoutHandle>(bglA, 1u)});
    if (plR.IsOk()) pl = plR.Value();
    auto vsR = dev.CreateShaderModule({StringView("trVs"), ShaderStage::Vertex, StringView("main"),
                                       StringView(kWebGL2TrailVsGlsl, strlen(kWebGL2TrailVsGlsl))});
    if (vsR.IsOk()) vs = vsR.Value();
    auto fsR = dev.CreateShaderModule({StringView("trFs"), ShaderStage::Fragment, StringView("main"),
                                       StringView(kWebGL2TrailFsGlsl, strlen(kWebGL2TrailFsGlsl))});
    if (fsR.IsOk()) fs = fsR.Value();
    auto uboR = dev.CreateBuffer({"gl_tr_ubo", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                  sizeof(TrailParamsStd140)});
    if (uboR.IsOk()) ubo = uboR.Value();
    if (!pl.IsValid() || !vs.IsValid() || !fs.IsValid() || !ubo.IsValid()) {
        snprintf(failBuf, failCap, "tr_res");
        cleanupPipeline();
        return false;
    }
    BindGroupEntry bge[1] = {{0u, BindGroupResource::FromBuffer(ubo, 0u, sizeof(TrailParamsStd140))}};
    auto bgR = dev.CreateBindGroup({"gl_tr_bg", bgl, Span<const BindGroupEntry>(bge, 1u)});
    if (bgR.IsOk()) bg = bgR.Value();

    PipelineUniformBlockMapping uboMap{};
    uboMap.group = 0u;
    uboMap.binding = 0u;
    uboMap.bindingPoint = 0u;
    uboMap.visibility = ShaderStage::Vertex;
    uboMap.byteSize = sizeof(TrailParamsStd140);
    uboMap.aliases[0] = {ShaderStage::Vertex, StringView("TrailParams_std140"), false};
    uboMap.aliasCount = 1u;
    PipelineProgramDesc prog{};
    prog.targetBackend = BackendType::WebGL2;
    prog.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
    prog.uniformBlocks = Span<const PipelineUniformBlockMapping>(&uboMap, 1u);

    const VertexBufferLayout vbl{0u, sizeof(Vertex2D), false};
    const VertexAttribute va[3] = {
        {0u, 0u, VertexFormat::Float32x2, 0u},
        {1u, 0u, VertexFormat::Unorm8x4, 8u},
        {2u, 0u, VertexFormat::Float32x2, 12u},
    };
    const ColorTargetState ct{Format::RGBA8Unorm};
    RenderPipelineDesc rpd{};
    rpd.label = StringView("gl_tr_pso");
    rpd.layout = pl;
    rpd.vertexShader = vs;
    rpd.fragmentShader = fs;
    rpd.vertexLayout = {Span<const VertexBufferLayout>(&vbl, 1u), Span<const VertexAttribute>(va, 3u)};
    rpd.primitive.topology = PrimitiveTopology::TriangleList;
    rpd.primitive.cullMode = CullMode::None;
    rpd.colorTargets = Span<const ColorTargetState>(&ct, 1u);
    rpd.programDesc = &prog;
    auto psoR = dev.CreateRenderPipeline(rpd);
    if (psoR.IsOk()) pso = psoR.Value();
    if (!bg.IsValid() || !pso.IsValid()) {
        snprintf(failBuf, failCap, "tr_pso:%.*s", static_cast<int>(dev.LastDiagnostic().Size()),
                 dev.LastDiagnostic().Data());
        cleanupPipeline();
        return false;
    }

    auto renderSink = [&](const MemoryGeometrySink& sink, u32 w, u32 h, Array<u8>& outPx) -> bool {
        BufferHandle vb{};
        BufferHandle ib{};
        TextureHandle rt{};
        TextureViewHandle rtv{};

        const u64 vbSz = static_cast<u64>(sink.Vertices().Size()) * sizeof(Vertex2D);
        const u64 ibSz = static_cast<u64>(sink.Indices16().Size()) * sizeof(u16);
        auto vbR = dev.CreateBuffer({"gl_tr_vb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU, vbSz});
        if (vbR.IsOk()) vb = vbR.Value();
        auto ibR = dev.CreateBuffer({"gl_tr_ib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU, ibSz});
        if (ibR.IsOk()) ib = ibR.Value();
        TextureDesc tDesc{};
        tDesc.dimension = TextureDimension::Dim2D;
        tDesc.extent = {w, h, 1u};
        tDesc.mipLevels = 1u;
        tDesc.format = Format::RGBA8Unorm;
        tDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
        auto rtR = dev.CreateTexture(tDesc);
        if (rtR.IsOk()) rt = rtR.Value();
        bool ok = vb.IsValid() && ib.IsValid() && rt.IsValid();
        if (ok) {
            auto rtvR = dev.CreateTextureView(rt, {});
            if (rtvR.IsOk()) {
                rtv = rtvR.Value();
            } else {
                ok = false;
            }
        }

        if (ok) {
            TrailParamsStd140 tp{{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)}, {0.0f, 0.0f, 0.0f, 0.0f}};
            ok = dev.WriteBuffer(ubo, 0u, Span<const u8>(reinterpret_cast<const u8*>(&tp), sizeof(tp))).IsOk() &&
                 dev.WriteBuffer(vb, 0u, Span<const u8>(reinterpret_cast<const u8*>(sink.Vertices().Data()), vbSz)).IsOk() &&
                 dev.WriteBuffer(ib, 0u, Span<const u8>(reinterpret_cast<const u8*>(sink.Indices16().Data()), ibSz)).IsOk();
        }
        if (ok) {
            CommandEncoder enc;
            RenderPassColorAttachment att{};
            att.view = rtv;
            att.loadOp = LoadOp::Clear;
            att.storeOp = StoreOp::Store;
            att.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
            ok = enc.Initialize(dev, alloc).IsOk() &&
                 enc.BeginRenderPass({"gl_tr_pass", Span<const RenderPassColorAttachment>(&att, 1u)}).IsOk() &&
                 enc.SetViewport(ViewportRect{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f}).IsOk() &&
                 enc.SetScissor(Rect2D{0, 0, w, h}).IsOk() && enc.SetPipeline(pso).IsOk() &&
                 enc.SetBindGroup(0u, bg).IsOk() && enc.SetVertexBuffer(0u, vb, 0u).IsOk() &&
                 enc.SetIndexBuffer(ib, IndexFormat::Uint16, 0u).IsOk() &&
                 enc.DrawIndexed(static_cast<u32>(sink.Indices16().Size()), 1u, 0u, 0, 0u).IsOk() &&
                 enc.EndRenderPass().IsOk();
            if (ok) {
                auto cb = enc.Finish();
                ok = cb.IsOk() && dev.Submit(cb.Value()).IsOk() && dev.WaitIdle().IsOk();
            }
        }
        if (ok) {
            const size_t bytes = static_cast<size_t>(w) * h * 4u;
            outPx.Clear();
            ok = outPx.Reserve(bytes);
            for (size_t i = 0u; ok && i < bytes; ++i) ok = outPx.TryPushBack(0u);
            if (ok) ok = dev.ReadTextureRGBA8TopLeft(rt, 0u, Span<u8>(outPx.Data(), bytes)).IsOk();
        }
        (void)dev.WaitIdle();
        if (rtv.IsValid()) (void)dev.DestroyTextureView(rtv);
        if (rt.IsValid()) (void)dev.DestroyTexture(rt);
        if (vb.IsValid()) (void)dev.DestroyBuffer(vb);
        if (ib.IsValid()) (void)dev.DestroyBuffer(ib);
        return ok;
    };

    TrailConfig cfg{};
    cfg.space = CoordinateSpace2D::World;
    cfg.samplingMode = TrailSamplingMode::Equidistant;
    cfg.overflowPolicy = TrailOverflowPolicy::StrictReject;
    cfg.spacing = 4.0;
    cfg.pointLifetime = 0.5;
    cfg.maxPoints = 64u;
    cfg.maxSubstepsPerStep = 32u;

    TrailHistory2D trail;
    if (trail.Initialize(alloc, cfg, 7u, 1u).IsErr() ||
        trail.StepSample(1u, 0.0, Vec2(20.0f, 64.0f)).IsErr() ||
        trail.StepSample(2u, 0.1, Vec2(88.0f, 64.0f)).IsErr()) {
        snprintf(failBuf, failCap, "tr_step1");
        cleanupPipeline();
        return false;
    }
    trail.Detach();
    if (trail.StepSample(3u, 0.2, Vec2(168.0f, 64.0f)).IsErr() ||
        trail.StepSample(4u, 0.3, Vec2(236.0f, 64.0f)).IsErr()) {
        snprintf(failBuf, failCap, "tr_step2");
        cleanupPipeline();
        return false;
    }

    StripStyle style{};
    style.widthStart = 12.0f;
    style.widthEnd = 12.0f;
    style.colorStartRGBA = 0xFF20E0FFu;
    style.colorEndRGBA = 0xFF20FF40u;
    GeometrySubmitMeta meta{};
    MemoryGeometrySink sMain, sHalf;
    if (sMain.Initialize(alloc).IsErr() || sHalf.Initialize(alloc).IsErr() ||
        trail.ExtractToSink(sMain, 0.3, style, Transform2D::Identity(), Transform2D::Identity(), 1.0f, meta).IsErr() ||
        trail.ExtractToSink(sHalf, 0.3, style, Transform2D::Identity(), Transform2D::Scaling(Vec2(0.5f, 0.5f)), 1.0f,
                            meta)
            .IsErr()) {
        snprintf(failBuf, failCap, "tr_extract");
        cleanupPipeline();
        return false;
    }

    Array<u8> mainPx(alloc);
    Array<u8> halfPx(alloc);
    if (!renderSink(sMain, 256u, 256u, mainPx) || !renderSink(sHalf, 128u, 128u, halfPx)) {
        snprintf(failBuf, failCap, "tr_render");
        cleanupPipeline();
        return false;
    }
    const u32 mR1 = CountLitPixels(mainPx.Data(), 256u, 256u, 24u, 58u, 84u, 70u);
    outMainGap = CountLitPixels(mainPx.Data(), 256u, 256u, 104u, 0u, 152u, 256u);
    const u32 mR2 = CountLitPixels(mainPx.Data(), 256u, 256u, 172u, 58u, 232u, 70u);
    const u32 hR1 = CountLitPixels(halfPx.Data(), 128u, 128u, 12u, 29u, 42u, 35u);
    outHalfGap = CountLitPixels(halfPx.Data(), 128u, 128u, 52u, 0u, 76u, 128u);
    const u32 hR2 = CountLitPixels(halfPx.Data(), 128u, 128u, 86u, 29u, 116u, 35u);
    StoreRgba8Png(alloc, 2u, 256u, 256u, mainPx.Data());

    // Slot reuse without cross-line artifacts
    trail.ReuseSlot(2u);
    if (trail.StepSample(1u, 10.0, Vec2(168.0f, 192.0f)).IsErr() ||
        trail.StepSample(2u, 10.1, Vec2(236.0f, 192.0f)).IsErr()) {
        snprintf(failBuf, failCap, "tr_reuse_step");
        cleanupPipeline();
        return false;
    }
    MemoryGeometrySink sReuse;
    Array<u8> reusePx(alloc);
    if (sReuse.Initialize(alloc).IsErr() ||
        trail.ExtractToSink(sReuse, 10.1, style, Transform2D::Identity(), Transform2D::Identity(), 1.0f, meta).IsErr() ||
        !renderSink(sReuse, 256u, 256u, reusePx)) {
        snprintf(failBuf, failCap, "tr_reuse_render");
        cleanupPipeline();
        return false;
    }
    outReuseGap = CountLitPixels(reusePx.Data(), 256u, 256u, 0u, 0u, 256u, 160u);
    const u32 rLit = CountLitPixels(reusePx.Data(), 256u, 256u, 172u, 186u, 232u, 198u);

    cleanupPipeline();

    if (mR1 <= 400u || mR2 <= 400u || outMainGap != 0u || hR1 <= 100u || hR2 <= 100u || outHalfGap != 0u ||
        outReuseGap != 0u || rLit <= 400u) {
        snprintf(failBuf, failCap, "tr_pixel_fail(mR1=%u,mGap=%u,mR2=%u,hGap=%u,reuseGap=%u,rLit=%u)", mR1,
                 outMainGap, mR2, outHalfGap, outReuseGap, rLit);
        return false;
    }
    return true;
}

} // namespace

extern "C" {

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const char* nova_vfx_webgl2_run() {
    ClearStoredPngs();
    gReportJson[0] = '\0';

    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    char failBuf[256]{};
    char rendererStr[256]{};
    char vendorStr[128]{};

    AnalyticRunMetrics gen1{};
    AnalyticRunMetrics gen2{};
    u32 v07MainGap = 999u;
    u32 v07HalfGap = 999u;
    u32 v07ReuseGap = 999u;
    bool computeAbsent = false;
    bool badLayoutRejected = false;
    u32 glErr1 = 999u;
    u32 glErr2 = 999u;
    bool ctxLost1 = true;
    bool ctxLost2 = true;
    size_t liveRes1 = 999u;
    size_t liveRes2 = 999u;
    u64 liveProgs1 = 999u;
    u64 liveProgs2 = 999u;

    // ---- Gen 1 WebGL2Device: V01 Analytic + Wraparound Diagnostic + V07 Trail + Failure + Perf ----
    {
        WebGL2DeviceDesc desc{};
        desc.canvasSelector = StringView("#nova-vfx-canvas");
        desc.width = 256u;
        desc.height = 256u;
        desc.uploadRingBytes = 2u * 1024u * 1024u;
        String diag(alloc);
        auto devRes = WebGL2Device::Create(alloc, desc, &diag);
        if (devRes.IsErr()) {
            WriteFailJson("create_gen1", diag.View().Data(), diag.View().Size());
            return gReportJson;
        }
        Unique<WebGL2Device> dev = static_cast<Unique<WebGL2Device>&&>(devRes.Value());
        const WebGL2ContextInfo& ci = dev->GetContextInfo();
        snprintf(rendererStr, sizeof(rendererStr), "%s", ci.renderer);
        snprintf(vendorStr, sizeof(vendorStr), "%s", ci.vendor);

        // Failure check: WebGL2 must NOT advertise Compute, and invalid analytic layout must be rejected!
        computeAbsent = !HasFeature(dev->GetFeatures(), Feature::Compute);
        AnalyticDualStreamLayoutSpec badSpec = MakeAnalyticDualStreamLayout(true);
        badSpec.attributes[6].format = VertexFormat::Float32;
        badLayoutRejected = !ValidateAnalyticDualStreamLayout(badSpec.Desc(), true).valid;

        gen1 = RunAnalyticSuiteOnDevice(*dev, alloc, true, true, failBuf, sizeof(failBuf));
        if (!gen1.ok) {
            WriteFailJson("gen1_analytic", failBuf, strlen(failBuf));
            return gReportJson;
        }
        if (!RunV07TrailOnWebGL2(*dev, alloc, v07MainGap, v07HalfGap, v07ReuseGap, failBuf, sizeof(failBuf))) {
            WriteFailJson("gen1_v07", failBuf, strlen(failBuf));
            return gReportJson;
        }
        glErr1 = dev->PollGlError();
        ctxLost1 = dev->IsContextLost();
        liveRes1 = CountLiveWebGL2Resources(*dev);
        liveProgs1 = dev->GetProgramStats().livePrograms;
    }

    // ---- Gen 2 WebGL2Device (Context Loss / Recreate Recovery): re-render & verify 0 pixel diff! ----
    {
        WebGL2DeviceDesc desc{};
        desc.canvasSelector = StringView("#nova-vfx-canvas");
        desc.width = 256u;
        desc.height = 256u;
        desc.uploadRingBytes = 2u * 1024u * 1024u;
        String diag(alloc);
        auto devRes = WebGL2Device::Create(alloc, desc, &diag);
        if (devRes.IsErr()) {
            WriteFailJson("create_gen2", diag.View().Data(), diag.View().Size());
            return gReportJson;
        }
        Unique<WebGL2Device> dev2 = static_cast<Unique<WebGL2Device>&&>(devRes.Value());
        gen2 = RunAnalyticSuiteOnDevice(*dev2, alloc, false, false, failBuf, sizeof(failBuf));
        if (!gen2.ok) {
            WriteFailJson("gen2_recovery", failBuf, strlen(failBuf));
            return gReportJson;
        }
        glErr2 = dev2->PollGlError();
        ctxLost2 = dev2->IsContextLost();
        liveRes2 = CountLiveWebGL2Resources(*dev2);
        liveProgs2 = dev2->GetProgramStats().livePrograms;
    }

    const bool recoveryExact = (gen2.haloStep45Hash == gen1.haloStep45Hash) &&
                               (gen2.diagDelta4Hash == gen1.diagDelta4Hash);
    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    const uint64_t invalidDeallocs = heap.InvalidDeallocationCount();
    const uint64_t crossCtxDeallocs = heap.CrossContextDeallocationCount();

    bool allFinite = true;
    const double dx0 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedX[0]), allFinite);
    const double dx1 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedX[1]), allFinite);
    const double dx2 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedX[2]), allFinite);
    const double dx3 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedX[3]), allFinite);
    const double dy0 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedY[0]), allFinite);
    const double dy1 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedY[1]), allFinite);
    const double dy2 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedY[2]), allFinite);
    const double dy3 = JsonSafeFinite(static_cast<double>(gen1.diagDecodedY[3]), allFinite);
    const double p50 = JsonSafeFinite(gen1.timeOnlyP50Us, allFinite);
    const double p95 = JsonSafeFinite(gen1.timeOnlyP95Us, allFinite);
    const double pMax = JsonSafeFinite(gen1.timeOnlyMaxUs, allFinite);

    const bool allocClean = (activeCount == 0u) && (activeBytes == 0u) && (invalidDeallocs == 0u) &&
                            (crossCtxDeallocs == 0u);
    const bool glClean = (glErr1 == 0u) && (glErr2 == 0u) && !ctxLost1 && !ctxLost2 && (liveRes1 == 0u) &&
                         (liveRes2 == 0u) && (liveProgs1 == 0u) && (liveProgs2 == 0u);
    const bool allOk = gen1.ok && gen2.ok && recoveryExact && computeAbsent && badLayoutRejected &&
                       glClean && allocClean && allFinite;

    char escVendor[512]{};
    char escRenderer[1024]{};
    EscapeJsonString(vendorStr, strlen(vendorStr), escVendor, sizeof(escVendor));
    EscapeJsonString(rendererStr, strlen(rendererStr), escRenderer, sizeof(escRenderer));

    snprintf(gReportJson, sizeof(gReportJson),
             "{\"status\":\"%s\","
             "\"vendor\":\"%s\",\"renderer\":\"%s\","
             "\"glErrGen1\":%u,\"glErrGen2\":%u,"
             "\"contextLostGen1\":%s,\"contextLostGen2\":%s,"
             "\"liveResourcesGen1\":%zu,\"liveResourcesGen2\":%zu,"
             "\"liveProgramsGen1\":%llu,\"liveProgramsGen2\":%llu,"
             "\"activeCount\":%llu,\"activeBytes\":%llu,"
             "\"invalidDeallocations\":%llu,\"crossContextDeallocations\":%llu,"
             "\"computeAbsent\":%s,\"badAnalyticLayoutRejected\":%s,"
             "\"v01Analytic\":{"
             "\"haloInitBirthBytes\":%llu,\"haloTimeOnlyBirthBytes\":%llu,"
             "\"haloAlpha15\":%u,\"haloAlpha44\":%u,\"haloAlpha45\":%u,\"haloAlpha46\":%u,"
             "\"haloRedrawDiffPixels\":%u,\"haloStep45Hash\":\"0x%016llx\","
             "\"diagInitBirthBytes\":%llu,\"diagTimeOnlyBirthBytes\":%llu,"
             "\"diagDelta4Rgba\":[%u,%u,%u,%u],"
             "\"diagDecodedX\":[%.4f,%.4f,%.4f,%.4f],\"diagDecodedY\":[%.4f,%.4f,%.4f,%.4f],"
             "\"diagDelta4Hash\":\"0x%016llx\"},"
             "\"v07Trail\":{\"mainGapLitPixels\":%u,\"halfGapLitPixels\":%u,\"reuseGapLitPixels\":%u},"
             "\"recovery\":{\"gen2HaloHashMatch\":%s,\"gen2DiagHashMatch\":%s},"
             "\"perfTimeOnlyRedrawUs\":{\"p50\":%.2f,\"p95\":%.2f,\"max\":%.2f,\"samples\":25}}",
             allOk ? "PASS" : "FAIL", escVendor, escRenderer, glErr1, glErr2,
             ctxLost1 ? "true" : "false", ctxLost2 ? "true" : "false", liveRes1, liveRes2,
             static_cast<unsigned long long>(liveProgs1), static_cast<unsigned long long>(liveProgs2),
             static_cast<unsigned long long>(activeCount), static_cast<unsigned long long>(activeBytes),
             static_cast<unsigned long long>(invalidDeallocs), static_cast<unsigned long long>(crossCtxDeallocs),
             computeAbsent ? "true" : "false", badLayoutRejected ? "true" : "false",
             static_cast<unsigned long long>(gen1.haloInitBirthBytes),
             static_cast<unsigned long long>(gen1.haloTimeOnlyBirthBytes), gen1.haloAlpha15, gen1.haloAlpha44,
             gen1.haloAlpha45, gen1.haloAlpha46, gen1.haloRedrawDiff,
             static_cast<unsigned long long>(gen1.haloStep45Hash),
             static_cast<unsigned long long>(gen1.diagInitBirthBytes),
             static_cast<unsigned long long>(gen1.diagTimeOnlyBirthBytes), gen1.diagDelta4Rgba[0],
             gen1.diagDelta4Rgba[1], gen1.diagDelta4Rgba[2], gen1.diagDelta4Rgba[3],
             dx0, dx1, dx2, dx3, dy0, dy1, dy2, dy3,
             static_cast<unsigned long long>(gen1.diagDelta4Hash), v07MainGap, v07HalfGap, v07ReuseGap,
             (gen2.haloStep45Hash == gen1.haloStep45Hash) ? "true" : "false",
             (gen2.diagDelta4Hash == gen1.diagDelta4Hash) ? "true" : "false", p50, p95, pMax);
    return gReportJson;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const uint8_t* nova_vfx_webgl2_get_png_ptr(int idx) {
    if (idx < 0 || static_cast<uint32_t>(idx) >= kMaxPngs) return nullptr;
    return gPngBufs[idx];
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
uint32_t nova_vfx_webgl2_get_png_size(int idx) {
    if (idx < 0 || static_cast<uint32_t>(idx) >= kMaxPngs) return 0u;
    return gPngSizes[idx];
}

} // extern "C"
