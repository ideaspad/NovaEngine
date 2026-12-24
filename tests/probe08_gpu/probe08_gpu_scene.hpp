#pragma once

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ai_probe.hpp"
#include "commands/command_encoder.hpp"
#include "device/device_base.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "probe_gpu_shaders.hpp"
#include "ui_system.hpp"

namespace nova::probe08_gpu {

inline constexpr uint32_t kWidth = 256u;
inline constexpr uint32_t kHeight = 256u;
inline constexpr uint32_t kImageBytes = kWidth * kHeight * 4u;
inline constexpr uint32_t kMaxQuads = 16u;
inline constexpr uint32_t kMaxVertices = kMaxQuads * 6u;

inline HeapAllocator gHeap;

struct QuadVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};
static_assert(sizeof(QuadVertex) == 32u);

inline bool CheckResult(Result<void> result, const char* context) noexcept {
    if (result.IsOk()) {
        return true;
    }
    const Error& err = result.GetError();
    printf("error context=%s code=%u position=%u msg=%.*s\n", context, static_cast<unsigned>(err.code), err.position,
           static_cast<int>(err.message.Size()), err.message.Data());
    return false;
}

template <class T>
inline Result<void> TakeHandle(Result<T> res, T& out) noexcept {
    if (res.IsErr()) {
        return res.GetError();
    }
    out = res.Value();
    return Result<void>::Success();
}

inline bool CheckDeviceClean(rhi::DeviceBase& device) noexcept {
    const size_t live = device.LiveBufferCount() + device.LiveTextureCount() + device.LiveTextureViewCount() +
                        device.LiveSamplerCount() + device.LiveShaderCount() + device.LiveBindGroupCount() +
                        device.LiveBindGroupLayoutCount() + device.LivePipelineLayoutCount() +
                        device.LiveRenderPipelineCount() + device.LiveFenceCount() + device.LiveSwapchainCount();
    const size_t pending = device.PendingDeferredCount();
    printf("live=%llu pending=%llu\n", static_cast<unsigned long long>(live), static_cast<unsigned long long>(pending));
    return live == 0u && pending == 0u;
}

inline bool CheckDeviceCleanTagged(rhi::DeviceBase& device, const char* tag) noexcept {
    const size_t live = device.LiveBufferCount() + device.LiveTextureCount() + device.LiveTextureViewCount() +
                        device.LiveSamplerCount() + device.LiveShaderCount() + device.LiveBindGroupCount() +
                        device.LiveBindGroupLayoutCount() + device.LivePipelineLayoutCount() +
                        device.LiveRenderPipelineCount() + device.LiveFenceCount() + device.LiveSwapchainCount();
    const size_t pending = device.PendingDeferredCount();
    printf("r10_probe08_device_clean tag=%s live=%llu pending=%llu\n", tag, static_cast<unsigned long long>(live),
           static_cast<unsigned long long>(pending));
    return live == 0u && pending == 0u;
}

inline bool CheckHeapClean() noexcept {
    printf("leaks=%llu bytes=%llu invalid=%llu\n", static_cast<unsigned long long>(gHeap.ActiveCount()),
           static_cast<unsigned long long>(gHeap.ActiveBytes()),
           static_cast<unsigned long long>(gHeap.InvalidDeallocationCount()));
    return gHeap.ActiveCount() == 0u && gHeap.ActiveBytes() == 0u && gHeap.InvalidDeallocationCount() == 0u &&
           gHeap.CrossContextDeallocationCount() == 0u;
}

// Minimal self-contained SHA-256 for zero-STL PNG digest emission & cross-check with Python qa_cli.
struct Sha256 {
    static constexpr uint32_t kK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };

    static inline uint32_t Rotr(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32u - n)); }

    static void Transform(uint32_t state[8], const uint8_t block[64]) noexcept {
        uint32_t w[64]{};
        for (unsigned i = 0u; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24u) |
                   (static_cast<uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(block[i * 4u + 2u]) << 8u) |
                   static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (unsigned i = 16u; i < 64u; ++i) {
            const uint32_t s0 = Rotr(w[i - 15u], 7u) ^ Rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = Rotr(w[i - 2u], 17u) ^ Rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (unsigned i = 0u; i < 64u; ++i) {
            const uint32_t S1 = Rotr(e, 6u) ^ Rotr(e, 11u) ^ Rotr(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = Rotr(a, 2u) ^ Rotr(a, 13u) ^ Rotr(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    static void DigestHex(Span<const uint8_t> data, char outHex[65]) noexcept {
        uint32_t state[8] = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
        };
        uint8_t tail[128]{};
        const size_t n = data.Size();
        const size_t full = (n / 64u) * 64u;
        for (size_t off = 0u; off < full; off += 64u) {
            Transform(state, data.Data() + off);
        }
        const size_t rem = n - full;
        if (rem > 0u) {
            memcpy(tail, data.Data() + full, rem);
        }
        tail[rem] = 0x80u;
        const size_t paddedLen = (rem + 9u <= 64u) ? 64u : 128u;
        const uint64_t bitLen = static_cast<uint64_t>(n) * 8ull;
        for (unsigned i = 0u; i < 8u; ++i) {
            tail[paddedLen - 1u - i] = static_cast<uint8_t>((bitLen >> (i * 8u)) & 0xFFu);
        }
        Transform(state, tail);
        if (paddedLen == 128u) {
            Transform(state, tail + 64u);
        }
        static constexpr char kHex[] = "0123456789abcdef";
        for (unsigned i = 0u; i < 8u; ++i) {
            for (unsigned j = 0u; j < 8u; ++j) {
                outHex[i * 8u + j] = kHex[(state[i] >> ((7u - j) * 4u)) & 0xFu];
            }
        }
        outHex[64] = '\0';
    }
};

struct JsonOut {
    String buf;
    bool ok = true;

    explicit JsonOut(AllocatorContext alloc) noexcept : buf(alloc) {}

    void Raw(StringView s) noexcept { ok = ok && buf.TryAppend(s); }
    void Bool(bool v) noexcept { Raw(v ? "true" : "false"); }
    void U64(uint64_t v) noexcept {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%llu", static_cast<unsigned long long>(v));
        Raw(tmp);
    }
    void I32(int32_t v) noexcept {
        char tmp[24];
        snprintf(tmp, sizeof(tmp), "%d", v);
        Raw(tmp);
    }
    void Str(StringView s) noexcept {
        Raw("\"");
        for (size_t i = 0u; i < s.Size(); ++i) {
            const uint8_t c = static_cast<uint8_t>(s[i]);
            if (c == '"' || c == '\\' || c < 0x20u) {
                char esc[8];
                snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                Raw(esc);
            } else {
                const char ch = static_cast<char>(c);
                Raw(StringView(&ch, 1u));
            }
        }
        Raw("\"");
    }
    void Hex(Span<const uint8_t> bytes) noexcept {
        Raw("\"");
        static constexpr char kHex[] = "0123456789abcdef";
        char chunk[128];
        size_t pos = 0u;
        for (size_t i = 0u; i < bytes.Size(); ++i) {
            const uint8_t b = bytes[i];
            chunk[pos++] = kHex[(b >> 4u) & 0x0Fu];
            chunk[pos++] = kHex[b & 0x0Fu];
            if (pos == sizeof(chunk)) {
                Raw(StringView(chunk, pos));
                pos = 0u;
            }
        }
        if (pos > 0u) {
            Raw(StringView(chunk, pos));
        }
        Raw("\"");
    }
};

// Real RmlUi 6.1 DOM presentation driving LocalProbe's Presentation contract (PROBE-08).
struct RmlUiPresentation final : probe::Presentation {
    AllocatorContext alloc{};
    ui::UiSystem uiSys;
    render::Graphics2D g2d;
    ui::UiContextHandle ctx{};
    ui::UiDocumentHandle doc{};
    ui::UiElementHandle scoreEl{};
    ui::UiElementHandle hitEl{};
    bool initialized = false;
    int lastScore = -1;
    int lastLeft = -1;
    bool lastBindScore = true;
    uint64_t lastLayoutVersion = 0u;
    ui::UiRectI lastScoreRect{16, 16, 40, 28};
    ui::UiRectI lastHitRect{24, 184, 120, 44};
    char scoreText[64]{};
    probe::Element probeElements[2]{};

    static constexpr char kBaseRcss[] =
        "body { font-family: NovaCJK; font-size: 16px; width: 256px; height: 256px; margin: 0px; padding: 0px; }\n"
        "#score { display: block; position: absolute; left: 16px; top: 16px; width: 40px; height: 28px; }\n"
        "#hit { display: block; position: absolute; left: 24px; top: 184px; width: 120px; height: 44px; }\n";

    static constexpr char kBaseRml[] =
        "<rml><head><link type=\"text/rcss\" href=\"probe08.rcss\"/></head>"
        "<body>"
        "<span id=\"score\">Score: 0</span>"
        "<button id=\"hit\">Hit</button>"
        "</body></rml>";

    bool Init(AllocatorContext allocator, rhi::IDevice* device) noexcept {
        alloc = allocator;
        if (!CheckResult(g2d.Initialize(alloc, 128u, 512u, 1024u), "Graphics2D::Initialize")) {
            return false;
        }
        ui::UiSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = device;
        cfg.graphics2D = &g2d;
        if (!CheckResult(uiSys.Initialize(cfg), "UiSystem::Initialize")) {
            return false;
        }
        if (!CheckResult(uiSys.SetMemoryFile("probe08.rcss", kBaseRcss), "SetMemoryFile.rcss") ||
            !CheckResult(uiSys.SetMemoryFile("probe08.rml", kBaseRml), "SetMemoryFile.rml")) {
            return false;
        }
        auto ctxRes = uiSys.CreateContext("probe08_main", static_cast<int32_t>(kWidth), static_cast<int32_t>(kHeight), 1.0f);
        if (ctxRes.IsErr()) {
            return CheckResult(ctxRes.GetError(), "UiSystem::CreateContext");
        }
        ctx = ctxRes.Value();
        auto docRes = uiSys.LoadDocumentFromFile(ctx, "probe08.rml");
        if (docRes.IsErr()) {
            return CheckResult(docRes.GetError(), "UiSystem::LoadDocumentFromFile");
        }
        doc = docRes.Value();
        if (!CheckResult(uiSys.UpdateContext(ctx, 0.0), "UiSystem::UpdateContext.init")) {
            return false;
        }
        auto sEl = uiSys.FindElementById(ctx, doc, "score");
        auto hEl = uiSys.FindElementById(ctx, doc, "hit");
        if (sEl.IsErr() || hEl.IsErr()) {
            return false;
        }
        scoreEl = sEl.Value();
        hitEl = hEl.Value();
        snprintf(scoreText, sizeof(scoreText), "Score: 0");
        initialized = true;
        RefreshSnapshot();
        lastScore = 0;
        lastLeft = 2;
        lastBindScore = true;
        return lastLayoutVersion > 0u && !lastScoreRect.IsEmpty() && !lastHitRect.IsEmpty();
    }

    void Shutdown() noexcept {
        if (initialized) {
            (void)uiSys.DestroyContext(ctx);
            uiSys.Shutdown();
            ctx = ui::UiContextHandle{};
            doc = ui::UiDocumentHandle{};
            scoreEl = ui::UiElementHandle{};
            hitEl = ui::UiElementHandle{};
            lastScore = -1;
            lastLeft = -1;
            lastBindScore = true;
            lastLayoutVersion = 0u;
            lastScoreRect = ui::UiRectI{16, 16, 40, 28};
            lastHitRect = ui::UiRectI{24, 184, 120, 44};
            initialized = false;
        }
    }

    void RefreshSnapshot() noexcept {
        ui::UiDomSnapshot snap{0u, 0, 0, 1.0f, Array<ui::UiDomNodeSnapshot>(alloc), 0u, 0u, 0u};
        if (uiSys.CaptureDomSnapshot(ctx, doc, alloc, snap).IsOk()) {
            lastLayoutVersion = snap.layoutVersion;
            if (const ui::UiDomNodeSnapshot* sn = snap.FindById("score")) {
                lastScoreRect = sn->hitRect;
            }
            if (const ui::UiDomNodeSnapshot* hn = snap.FindById("hit")) {
                lastHitRect = hn->hitRect;
            }
        }
    }

    probe::Layout Query(probe::ViewState state) override {
        if (initialized &&
            (state.score != lastScore || state.left != lastLeft || state.bindScore != lastBindScore)) {
            const int shown = state.bindScore ? state.score : 0;
            snprintf(scoreText, sizeof(scoreText), "Score: %d", shown);
            (void)uiSys.SetElementText(scoreEl, scoreText);
            int scoreWidth = 40 + shown * 4;
            if (scoreWidth > 224) {
                scoreWidth = 224;
            }
            const int hitLeft = 16 + state.left * 4;
            char theme[256];
            snprintf(theme, sizeof(theme),
                     "#score { display: block; position: absolute; left: 16px; top: 16px; width: %dpx; height: 28px; }\n"
                     "#hit { display: block; position: absolute; left: %dpx; top: 184px; width: 120px; height: 44px; }\n",
                     scoreWidth, hitLeft);
            (void)uiSys.ApplyThemeStylesheet(ctx, doc, theme, true);
            (void)uiSys.UpdateContext(ctx, 0.0);
            RefreshSnapshot();
            lastScore = state.score;
            lastLeft = state.left;
            lastBindScore = state.bindScore;
        }
        probeElements[0] = {
            "score", "span", scoreText,
            lastScoreRect.x, lastScoreRect.y, lastScoreRect.width, lastScoreRect.height,
            true, false,
        };
        probeElements[1] = {
            "hit", "button", "Hit",
            lastHitRect.x, lastHitRect.y, lastHitRect.width, lastHitRect.height,
            true, true,
        };
        return {kWidth, kHeight, 1u, lastLayoutVersion, {probeElements, 2u}};
    }
};

// Software-only Readback provider used for Negative Case 1a (proving CaptureFrameGpu rejects software Readback).
struct SoftwareOnlyReadback final : probe::Readback {
    uint8_t rgba[16u * 16u * 4u]{};
    uint64_t Epoch() const override { return 1u; }
    Result<void> Submit(uint64_t, probe::ViewState, unsigned) override { return {}; }
    Result<probe::Pixels> Poll(uint64_t) override {
        return probe::Pixels{1u, 0u, 1u, 16u, 16u, {rgba, sizeof(rgba)}};
    }
    void Cancel(uint64_t) override {}
};

// Real hardware GPU capture provider (Chrome WebGL2) implementing probe::GpuCaptureSource.
template <class DeviceT>
struct HardwareGpuCaptureSource final : probe::GpuCaptureSource {
    using ReadbackFn = Result<void> (*)(DeviceT&, rhi::TextureHandle, Span<uint8_t>);

    DeviceT& device;
    ReadbackFn readbackFn;
    RmlUiPresentation& dom;
    probe::CaptureSource sourceKind;
    AllocatorContext alloc{};

    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::BufferHandle vertexBuf{};
    rhi::ShaderModuleHandle vertShader{};
    rhi::ShaderModuleHandle fragShader{};
    rhi::PipelineLayoutHandle pipeLayout{};
    rhi::RenderPipelineHandle pipeline{};
    bool resourcesReady = false;

    uint64_t deviceEpoch = 1u;
    uint64_t submittedFrameId = 0u;
    uint64_t activeTaskId = 0u;
    bool readyToReturn = false;
    probe::GpuCaptureRequest activeReq{};
    uint8_t readbackRgba[kImageBytes]{};

    // Fault-injection hooks exclusively for the PROBE-08 negative proofs:
    bool forceUnsupportedReadback = false;
    bool spoofSoftwareSourceOnQuery = false;
    bool spoofSoftwareOnPoll = false;
    bool returnEmptyRgbaOnPoll = false;
    bool returnTruncatedRgbaOnPoll = false;
    bool forcePendingForeverOnPoll = false;
    uint64_t tamperSessionIdDelta = 0u;
    uint64_t tamperWorldEpochDelta = 0u;
    uint64_t tamperDeviceEpochDelta = 0u;
    uint64_t tamperTickDelta = 0u;
    uint64_t tamperInputSeqDelta = 0u;
    uint64_t tamperDomVersionDelta = 0u;
    uint64_t tamperFrameIdDelta = 0u;

    HardwareGpuCaptureSource(DeviceT& dev, ReadbackFn rb, RmlUiPresentation& presentation,
                             probe::CaptureSource kind, AllocatorContext allocator) noexcept
        : device(dev), readbackFn(rb), dom(presentation), sourceKind(kind), alloc(allocator) {
        deviceEpoch = static_cast<uint64_t>(device.GetEpoch());
        if (deviceEpoch == 0u) {
            deviceEpoch = 1u;
        }
    }

    bool InitResources() noexcept {
        const OfflineShaders shaders = GetOfflineShaders();
        rhi::TextureDesc td{};
        td.label = "Probe08.ColorRT";
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{kWidth, kHeight, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        if (!CheckResult(TakeHandle(device.CreateTexture(td), colorTex), "CreateTexture")) {
            return false;
        }
        rhi::TextureViewDesc tvd{};
        tvd.label = "Probe08.ColorView";
        if (!CheckResult(TakeHandle(device.CreateTextureView(colorTex, tvd), colorView), "CreateTextureView")) {
            return false;
        }
        rhi::BufferDesc bd{};
        bd.label = "Probe08.QuadVerts";
        bd.size = kMaxVertices * sizeof(QuadVertex);
        bd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        if (!CheckResult(TakeHandle(device.CreateBuffer(bd), vertexBuf), "CreateBuffer")) {
            return false;
        }
        if (!CheckResult(TakeHandle(device.CreateShaderModule({"probe08.vs", rhi::ShaderStage::Vertex, "main", shaders.vert}), vertShader),
                         "CreateShaderModule.vert")) {
            return false;
        }
        if (!CheckResult(TakeHandle(device.CreateShaderModule({"probe08.fs", rhi::ShaderStage::Fragment, "main", shaders.frag}), fragShader),
                         "CreateShaderModule.frag")) {
            return false;
        }
        rhi::PipelineLayoutDesc pld{};
        pld.label = "Probe08.PipeLayout";
        if (!CheckResult(TakeHandle(device.CreatePipelineLayout(pld), pipeLayout), "CreatePipelineLayout")) {
            return false;
        }
        const rhi::VertexBufferLayout vbl{0u, sizeof(QuadVertex), false};
        const rhi::VertexAttribute attrs[2] = {
            {0u, 0u, rhi::VertexFormat::Float32x4, 0u},
            {1u, 0u, rhi::VertexFormat::Float32x4, 16u},
        };
        rhi::ColorTargetState target{};
        target.format = rhi::Format::RGBA8Unorm;
        target.blend.enabled = false;

        rhi::RenderPipelineDesc rpd{};
        rpd.label = "Probe08.QuadPipeline";
        rpd.layout = pipeLayout;
        rpd.vertexShader = vertShader;
        rpd.fragmentShader = fragShader;
        rpd.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&vbl, 1u);
        rpd.vertexLayout.attributes = Span<const rhi::VertexAttribute>(attrs, 2u);
        rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        rpd.primitive.cullMode = rhi::CullMode::None;
        rpd.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
        if (!CheckResult(TakeHandle(device.CreateRenderPipeline(rpd), pipeline), "CreateRenderPipeline")) {
            return false;
        }
        resourcesReady = true;
        return true;
    }

    void DestroyResources() noexcept {
        if (!resourcesReady) {
            return;
        }
        (void)device.DestroyRenderPipeline(pipeline);
        (void)device.DestroyPipelineLayout(pipeLayout);
        (void)device.DestroyShaderModule(fragShader);
        (void)device.DestroyShaderModule(vertShader);
        (void)device.DestroyBuffer(vertexBuf);
        (void)device.DestroyTextureView(colorView);
        (void)device.DestroyTexture(colorTex);
        pipeline = rhi::RenderPipelineHandle{};
        pipeLayout = rhi::PipelineLayoutHandle{};
        fragShader = rhi::ShaderModuleHandle{};
        vertShader = rhi::ShaderModuleHandle{};
        vertexBuf = rhi::BufferHandle{};
        colorView = rhi::TextureViewHandle{};
        colorTex = rhi::TextureHandle{};
        activeTaskId = 0u;
        readyToReturn = false;
        (void)device.WaitIdle();
        device.Poll();
        resourcesReady = false;
    }

    void ResetFaults() noexcept {
        forceUnsupportedReadback = false;
        spoofSoftwareSourceOnQuery = false;
        spoofSoftwareOnPoll = false;
        returnEmptyRgbaOnPoll = false;
        returnTruncatedRgbaOnPoll = false;
        forcePendingForeverOnPoll = false;
        tamperSessionIdDelta = 0u;
        tamperWorldEpochDelta = 0u;
        tamperDeviceEpochDelta = 0u;
        tamperTickDelta = 0u;
        tamperInputSeqDelta = 0u;
        tamperDomVersionDelta = 0u;
        tamperFrameIdDelta = 0u;
    }

    static void PushQuad(QuadVertex* verts, uint32_t& count, float x, float y, float w, float h,
                         uint8_t r8, uint8_t g8, uint8_t b8, uint8_t a8) noexcept {
        if (count + 6u > kMaxVertices) {
            return;
        }
        const float r = static_cast<float>(r8) / 255.0f;
        const float g = static_cast<float>(g8) / 255.0f;
        const float b = static_cast<float>(b8) / 255.0f;
        const float a = static_cast<float>(a8) / 255.0f;
        const float x1 = x + w;
        const float y1 = y + h;
        verts[count++] = {x,  y,  0.0f, 1.0f, r, g, b, a};
        verts[count++] = {x1, y,  0.0f, 1.0f, r, g, b, a};
        verts[count++] = {x1, y1, 0.0f, 1.0f, r, g, b, a};
        verts[count++] = {x,  y,  0.0f, 1.0f, r, g, b, a};
        verts[count++] = {x1, y1, 0.0f, 1.0f, r, g, b, a};
        verts[count++] = {x,  y1, 0.0f, 1.0f, r, g, b, a};
    }

    probe::CaptureSource Source() const noexcept override {
        return spoofSoftwareSourceOnQuery ? probe::CaptureSource::SoftwareOffscreen : sourceKind;
    }

    bool SupportsReadback() const noexcept override {
        return !forceUnsupportedReadback && resourcesReady;
    }

    uint64_t DeviceEpoch() const noexcept override {
        return deviceEpoch;
    }

    uint64_t LastSubmittedFrameId() const noexcept override {
        return submittedFrameId;
    }

    Result<void> SubmitGpuCapture(const probe::GpuCaptureRequest& req) override {
        if (!resourcesReady || activeTaskId != 0u) {
            return Error{ErrorCode::InvalidState, "Probe08Gpu", "not ready or busy"};
        }
        if (req.maxWidth < kWidth) {
            return Error{ErrorCode::InvalidArgument, "Probe08Gpu", "maxWidth too narrow"};
        }
        const probe::Layout layout = dom.Query(req.view);
        QuadVertex verts[kMaxVertices]{};
        uint32_t vCount = 0u;

        // 1. Score HUD background + dynamic width score fill inside RmlUi computed #score rect.
        const probe::Element& scoreElem = layout.elements[0];
        PushQuad(verts, vCount, static_cast<float>(scoreElem.x), static_cast<float>(scoreElem.y),
                 static_cast<float>(scoreElem.w), static_cast<float>(scoreElem.h),
                 245u, 190u, 45u, 255u);

        // 2. Player avatar entity reflecting simTick + hot-reload score tier.
        const float px = 24.0f + static_cast<float>(req.simTick % 6u) * 32.0f;
        const bool boosted = req.view.score >= 30;
        PushQuad(verts, vCount, px, 96.0f, 36.0f, 36.0f,
                 boosted ? 64u : 48u, boosted ? 224u : 200u, boosted ? 128u : 235u, 255u);

        // 3. Clickable #hit button at exact RmlUi computed DOM hitRect.
        const probe::Element& hitElem = layout.elements[1];
        PushQuad(verts, vCount, static_cast<float>(hitElem.x), static_cast<float>(hitElem.y),
                 static_cast<float>(hitElem.w), static_cast<float>(hitElem.h),
                 32u, 130u, 235u, 255u);
        if (req.inputSeq > 0u) {
            PushQuad(verts, vCount, static_cast<float>(hitElem.x + 8), static_cast<float>(hitElem.y + 8),
                     static_cast<float>(hitElem.w - 16), static_cast<float>(hitElem.h - 16),
                     220u, 240u, 255u, 255u);
        }

        const size_t uploadBytes = static_cast<size_t>(vCount) * sizeof(QuadVertex);
        auto writeRes = device.WriteBuffer(vertexBuf, 0u,
                                           Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts), uploadBytes));
        if (writeRes.IsErr()) {
            return writeRes.GetError();
        }

        rhi::CommandEncoder enc;
        auto encInit = enc.Initialize(device, alloc, {});
        if (encInit.IsErr()) {
            return encInit.GetError();
        }
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = colorView;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        colorAtt.clearValue = rhi::ColorF{20.0f / 255.0f, 28.0f / 255.0f, 41.0f / 255.0f, 1.0f};
        rhi::RenderPassDesc rp{};
        rp.label = "Probe08.Pass";
        rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        if (auto r = enc.BeginRenderPass(rp); r.IsErr()) {
            return r.GetError();
        }
        if (auto r = enc.SetViewport(rhi::ViewportRect{0.0f, 0.0f, static_cast<float>(kWidth),
                                                       static_cast<float>(kHeight), 0.0f, 1.0f}); r.IsErr()) {
            return r.GetError();
        }
        if (auto r = enc.SetScissor({0, 0, kWidth, kHeight}); r.IsErr()) {
            return r.GetError();
        }
        if (auto r = enc.SetPipeline(pipeline); r.IsErr()) {
            return r.GetError();
        }
        if (auto r = enc.SetVertexBuffer(0u, vertexBuf, 0u); r.IsErr()) {
            return r.GetError();
        }
        if (auto r = enc.Draw(vCount, 1u, 0u, 0u); r.IsErr()) {
            return r.GetError();
        }
        if (auto r = enc.EndRenderPass(); r.IsErr()) {
            return r.GetError();
        }

        auto cmdRes = enc.Finish();
        if (cmdRes.IsErr()) {
            return cmdRes.GetError();
        }
        auto subRes = device.Submit(cmdRes.Value());
        if (subRes.IsErr()) {
            return subRes.GetError();
        }
        if (auto r = device.WaitIdle(); r.IsErr()) {
            return r.GetError();
        }
        device.Poll();

        // Real hardware GPU readback (WebGL2Device::ReadTextureRGBA8TopLeft).
        memset(readbackRgba, 0, sizeof(readbackRgba));
        auto rbRes = readbackFn(device, colorTex, Span<uint8_t>(readbackRgba, sizeof(readbackRgba)));
        if (rbRes.IsErr()) {
            return rbRes.GetError();
        }

        ++submittedFrameId;
        activeTaskId = req.taskId;
        activeReq = req;
        readyToReturn = false;
        return {};
    }

    Result<probe::Pixels> PollGpuCapture(uint64_t taskId) override {
        if (taskId != activeTaskId) {
            return Error{ErrorCode::InvalidHandle, "Probe08Gpu", "ticket mismatch"};
        }
        if (forcePendingForeverOnPoll) {
            return Error{ErrorCode::InvalidState, "Probe08Gpu", "gpu readback pending"};
        }
        if (!readyToReturn) {
            readyToReturn = true;
            return Error{ErrorCode::InvalidState, "Probe08Gpu", "gpu readback pending"};
        }
        activeTaskId = 0u;
        probe::Pixels px{};
        px.frameId = submittedFrameId + tamperFrameIdDelta;
        px.tick = activeReq.simTick + tamperTickDelta;
        px.deviceEpoch = deviceEpoch - tamperDeviceEpochDelta;
        px.width = kWidth;
        px.height = kHeight;
        if (returnEmptyRgbaOnPoll) {
            px.rgba = Span<const uint8_t>{};
        } else if (returnTruncatedRgbaOnPoll) {
            px.rgba = Span<const uint8_t>(readbackRgba, sizeof(readbackRgba) / 2u);
        } else {
            px.rgba = Span<const uint8_t>(readbackRgba, sizeof(readbackRgba));
        }
        px.source = spoofSoftwareOnPoll ? probe::CaptureSource::SoftwareOffscreen : sourceKind;
        px.gpuReadback = !spoofSoftwareOnPoll;
        px.sessionId = activeReq.sessionId + tamperSessionIdDelta;
        px.worldEpoch = activeReq.worldEpoch + tamperWorldEpochDelta;
        px.inputSeq = activeReq.inputSeq + tamperInputSeqDelta;
        px.domVersion = activeReq.domVersion + tamperDomVersionDelta;
        px.stagingBytes = sizeof(readbackRgba);
        return px;
    }

    void CancelGpuCapture(uint64_t taskId) noexcept override {
        if (activeTaskId == taskId) {
            activeTaskId = 0u;
            readyToReturn = false;
        }
    }
};

struct RecordedCapture {
    probe::Frame frame;
    ui::UiRectI scoreRect{};
    ui::UiRectI hitRect{};
    int32_t score = 0;
    char pngSha256[65]{};

    explicit RecordedCapture(AllocatorContext alloc) noexcept : frame{0u, 0u, 0u, 0u, Array<uint8_t>(alloc)} {}
};

// Runs full PROBE-08 real GPU correlation (3 progressive frames) + all 4 negative rejections,
// and writes a JSON report compatible with `tools/qa_cli/nova_qa.py verify-gpu-capture`.
template <class DeviceT>
inline bool RunProbe08GpuSuite(DeviceT& device,
                               Result<void> (*readbackFn)(DeviceT&, rhi::TextureHandle, Span<uint8_t>),
                               probe::CaptureSource sourceKind,
                               const char* adapterName,
                               String& outReportJson,
                               probe::ClockNsFn clockFn = nullptr,
                               bool (*checkGlClean)(DeviceT&, const char*) = nullptr) noexcept {
    AllocatorContext alloc = gHeap.Context();
    auto assertGl = [&](const char* stage) noexcept -> bool {
        if (checkGlClean != nullptr && !checkGlClean(device, stage)) {
            printf("FAIL gl_clean stage=%s\n", stage);
            return false;
        }
        return true;
    };
    constexpr uint64_t kSessionId = 90801ull;
    constexpr uint64_t kBundleDigest = 0x50524f42453038ull;
    constexpr char kRulePlus10[] =
        "options gen2\nrequire nova_host\n[export]\n"
        "def hit(var host : HostState; delta : int) : int {\n"
        "    let score = read_field(host, 7) + delta * 10\n"
        "    write_field(host, 7, score)\n"
        "    return score\n"
        "}\n";
    constexpr char kRulePlus20[] =
        "options gen2\nrequire nova_host\n[export]\n"
        "def hit(var host : HostState; delta : int) : int {\n"
        "    let score = read_field(host, 7) + delta * 20\n"
        "    write_field(host, 7, score)\n"
        "    return score\n"
        "}\n";

    RmlUiPresentation dom;
    if (!dom.Init(alloc, &device)) {
        printf("FAIL RmlUiPresentation::Init\n");
        return false;
    }

    HardwareGpuCaptureSource<DeviceT> gpuSrc(device, readbackFn, dom, sourceKind, alloc);
    if (!gpuSrc.InitResources()) {
        printf("FAIL HardwareGpuCaptureSource::InitResources\n");
        dom.Shutdown();
        return false;
    }

    bool allOk = assertGl("post_init_resources");
    uint64_t negSoftwareErr = 0u;
    uint64_t negSoftwareSpoofPollErr = 0u;
    uint64_t negSoftwareOnlyErr = 0u;
    uint64_t negStaleEpochErr = 0u;
    uint64_t negStaleEpochPollErr = 0u;
    uint64_t negMissingReadbackErr = 0u;
    uint64_t negEmptyRgbaErr = 0u;
    uint64_t negCrossResetErr = 0u;
    uint64_t negCrossSessionErr = 0u;
    uint64_t negCrossEpochErr = 0u;
    uint64_t negMismatchDomErr = 0u;
    uint64_t negMismatchTickErr = 0u;
    uint64_t negDuplicateFrameErr = 0u;
    bool newEpochFrame1Accepted = false;
    // Round 10 expanded negative / boundary / parity / resource-lifecycle checks:
    uint64_t negZeroWidthErr = 0u;
    uint64_t negOversizedWidthErr = 0u;
    uint64_t negNarrowWidthErr = 0u;
    uint64_t negZeroDeviceEpochErr = 0u;
    uint64_t negBusyInFlightErr = 0u;
    uint64_t negWrongTicketErr = 0u;
    uint64_t negTamperedFrameIdErr = 0u;
    uint64_t negTamperedInputSeqErr = 0u;
    uint64_t negTruncatedRgbaErr = 0u;
    uint64_t negPollTimeoutCancelErr = 0u;
    uint64_t negPresentedZeroErr = 0u;
    bool multiFrameParity3x = false;
    bool lifecycleCycle1Clean = false;
    bool lifecycleCycle2Parity = false;
    bool observationStatsOk = false;

    RecordedCapture cap0(alloc), cap1(alloc), cap2(alloc);
    uint64_t positiveSessionId = kSessionId;
    uint64_t positiveWorldEpoch = 0u;
    uint64_t positiveDeviceEpoch = gpuSrc.DeviceEpoch();

    {
        probe::LocalProbe probe;
        probe::Config cfg{kSessionId, kBundleDigest};
        cfg.profile = probe::BuildProfile::Development;
        cfg.local = true;
        cfg.dom = &dom;
        cfg.pixels = nullptr;
        cfg.gpuCapture = &gpuSrc;
        cfg.buildId = "probe08-webgl2-v1";
        cfg.clockNs = clockFn;

        auto openRes = probe.Open(alloc, cfg, 42u);
        if (!openRes) {
            printf("FAIL LocalProbe::Open\n");
            allOk = false;
        }
        positiveWorldEpoch = probe.Info().worldEpoch;
        uint64_t reqSeq = 0u;
        auto nextReq = [&]() -> probe::Request { return {kSessionId, probe.Info().worldEpoch, ++reqSeq}; };

        // Load +10 scoring rule cleanly at tick 0.
        if (allOk) {
            probe::FileUpdate f10{"res://patch/game.das", kRulePlus10};
            const auto rReq = nextReq();
            auto st = probe.HotReload(rReq, probe.Info().bundleDigest, {&f10, 1u});
            auto cm = st ? probe.CommitBoundary(rReq) : st;
            if (!cm || !cm.Value().committed) {
                printf("FAIL HotReload +10\n");
                allOk = false;
            }
        }

        // ---- Positive Capture 0: Initial state (simTick=0, inputSeq=0, score=0) ----
        if (allOk) {
            auto snap = probe.InspectSceneJson(nextReq());
            if (!snap || strstr(snap.Value().TryCStr(), "\"supportsReadback\":true") == nullptr) {
                printf("FAIL InspectSceneJson cap0\n");
                allOk = false;
            }
            const auto t0 = nextReq();
            auto sub0 = probe.CaptureFrameGpu(t0, kWidth);
            Result<probe::Frame> done0 = sub0 ? probe.CompleteGpuFrame(t0) : Result<probe::Frame>(sub0.GetError());
            if (done0.IsErr() && done0.Code() == ErrorCode::InvalidState) {
                done0 = probe.CompleteGpuFrame(t0);
            }
            if (!done0) {
                printf("FAIL CompleteGpuFrame cap0 code=%u\n", static_cast<unsigned>(done0.Code()));
                allOk = false;
            } else {
                cap0.frame = static_cast<probe::Frame&&>(done0.Value());
                cap0.score = 0;
                Sha256::DigestHex({cap0.frame.png.Data(), cap0.frame.png.Size()}, cap0.pngSha256);
                const bool domOk = cap0.frame.frozenDom.valid && cap0.frame.frozenDom.elements.Size() == 2u &&
                                   StringView(cap0.frame.frozenDom.elements.Data()[0].id) == "score" &&
                                   StringView(cap0.frame.frozenDom.elements.Data()[0].text) == "Score: 0" &&
                                   StringView(cap0.frame.frozenDom.elements.Data()[1].id) == "hit";
                if (domOk) {
                    const auto& se = cap0.frame.frozenDom.elements.Data()[0];
                    const auto& he = cap0.frame.frozenDom.elements.Data()[1];
                    cap0.scoreRect = {se.x, se.y, se.w, se.h};
                    cap0.hitRect = {he.x, he.y, he.w, he.h};
                }
                const auto& m0 = cap0.frame.metrics;
                const bool costOk = m0.sourcePixelBytes == kImageBytes && m0.pngOutputBytes == cap0.frame.png.Size() &&
                                    m0.deviceStagingBytes == kImageBytes &&
                                    m0.peakObservationBytes == kImageBytes + m0.pngOutputBytes + kImageBytes &&
                                    m0.timingsAvailable == (clockFn != nullptr);
                if (!domOk || !costOk || cap0.frame.stateHash == 0u || cap0.frame.source != sourceKind ||
                    !cap0.frame.gpuReadback || cap0.frame.frameId != 1u || cap0.frame.tick != 0u ||
                    cap0.frame.inputSeq != 0u || cap0.frame.domVersion == 0u || cap0.frame.sessionId != kSessionId ||
                    cap0.frame.worldEpoch != positiveWorldEpoch || cap0.frame.deviceEpoch != positiveDeviceEpoch ||
                    !assertGl("post_cap0")) {
                    printf("FAIL cap0 correlation invariants domOk=%d costOk=%d\n", int(domOk), int(costOk));
                    allOk = false;
                }
            }
        }

        // ---- Positive Capture 1: Real click inside RmlUi #hit hit-box -> score=10, step AFTER submit! ----
        if (allOk) {
            const probe::Injection click1{1u, probe::Action::Click, dom.lastHitRect.CenterX(), dom.lastHitRect.CenterY()};
            auto inj1 = probe.InjectInput(nextReq(), {&click1, 1u});
            auto step1 = probe.StepHeadless(nextReq(), 1u);
            if (!inj1 || !step1.ok || step1.endTick != 1u) {
                printf("FAIL step1\n");
                allOk = false;
            }
            // Refresh RmlUi layout via InspectSceneJson before capture.
            auto snap1 = probe.InspectSceneJson(nextReq());
            if (!snap1 || strstr(snap1.Value().TryCStr(), "\"score\":10") == nullptr ||
                strstr(snap1.Value().TryCStr(), "\"lastHit\":\"hit\"") == nullptr ||
                strstr(snap1.Value().TryCStr(), "\"lastSequence\":\"4\"") == nullptr) {
                printf("FAIL snap1 score=10\n");
                allOk = false;
            }
            const uint64_t expectedDomV1 = dom.lastLayoutVersion;
            const ui::UiRectI expectedScoreRect1 = dom.lastScoreRect;
            const ui::UiRectI expectedHitRect1 = dom.lastHitRect;

            const auto t1 = nextReq();
            auto sub1 = probe.CaptureFrameGpu(t1, kWidth);
            Result<probe::Frame> done1 = sub1 ? probe.CompleteGpuFrame(t1) : Result<probe::Frame>(sub1.GetError());
            // Advance simulation by 1 tick BEFORE completing GPU readback!
            // PROBE-08 requires frame correlation to match frozen submit-time tick=1, NOT latest tick=2.
            auto extraStep = probe.StepHeadless(nextReq(), 1u);
            if (extraStep.ok && done1.IsErr() && done1.Code() == ErrorCode::InvalidState) {
                done1 = probe.CompleteGpuFrame(t1);
            }
            if (!done1) {
                printf("FAIL CompleteGpuFrame cap1 code=%u\n", static_cast<unsigned>(done1.Code()));
                allOk = false;
            } else {
                cap1.frame = static_cast<probe::Frame&&>(done1.Value());
                cap1.score = 10;
                Sha256::DigestHex({cap1.frame.png.Data(), cap1.frame.png.Size()}, cap1.pngSha256);
                const bool domOk = cap1.frame.frozenDom.valid && cap1.frame.frozenDom.elements.Size() == 2u &&
                                   StringView(cap1.frame.frozenDom.elements.Data()[0].id) == "score" &&
                                   StringView(cap1.frame.frozenDom.elements.Data()[0].text) == "Score: 10" &&
                                   StringView(cap1.frame.frozenDom.elements.Data()[1].id) == "hit";
                if (domOk) {
                    const auto& se = cap1.frame.frozenDom.elements.Data()[0];
                    const auto& he = cap1.frame.frozenDom.elements.Data()[1];
                    cap1.scoreRect = {se.x, se.y, se.w, se.h};
                    cap1.hitRect = {he.x, he.y, he.w, he.h};
                }
                const auto& m1 = cap1.frame.metrics;
                const bool costOk = m1.sourcePixelBytes == kImageBytes && m1.pngOutputBytes == cap1.frame.png.Size() &&
                                    m1.deviceStagingBytes == kImageBytes &&
                                    m1.peakObservationBytes == kImageBytes + m1.pngOutputBytes + kImageBytes &&
                                    m1.timingsAvailable == (clockFn != nullptr);
                if (!domOk || !costOk || cap1.frame.stateHash != step1.stateHash ||
                    cap1.scoreRect.width != expectedScoreRect1.width || cap1.hitRect.width != expectedHitRect1.width ||
                    cap1.frame.source != sourceKind || !cap1.frame.gpuReadback || cap1.frame.frameId != 2u ||
                    cap1.frame.tick != 1u || cap1.frame.inputSeq != 4u || cap1.frame.domVersion != expectedDomV1 ||
                    cap1.frame.domVersion <= cap0.frame.domVersion || !assertGl("post_cap1")) {
                    printf("FAIL cap1 correlation invariants tick=%llu seq=%llu dom=%llu domOk=%d costOk=%d\n",
                           static_cast<unsigned long long>(cap1.frame.tick),
                           static_cast<unsigned long long>(cap1.frame.inputSeq),
                           static_cast<unsigned long long>(cap1.frame.domVersion), int(domOk), int(costOk));
                    allOk = false;
                }
            }
        }

        // ---- Positive Capture 2: Hot-reload +20 rule, click #hit at tick 3 -> score=30 ----
        if (allOk) {
            probe::FileUpdate f20{"res://patch/game.das", kRulePlus20};
            const auto rReq2 = nextReq();
            auto st2 = probe.HotReload(rReq2, probe.Info().bundleDigest, {&f20, 1u});
            auto cm2 = st2 ? probe.CommitBoundary(rReq2) : st2;
            const probe::Injection click2{3u, probe::Action::Click, dom.lastHitRect.CenterX(), dom.lastHitRect.CenterY()};
            auto inj2 = probe.InjectInput(nextReq(), {&click2, 1u});
            auto step2 = probe.StepHeadless(nextReq(), 1u);
            auto snap2 = probe.InspectSceneJson(nextReq());
            if (!cm2 || !cm2.Value().committed || !inj2 || !step2.ok || step2.endTick != 3u || !snap2 ||
                strstr(snap2.Value().TryCStr(), "\"score\":30") == nullptr ||
                strstr(snap2.Value().TryCStr(), "\"lastSequence\":\"6\"") == nullptr) {
                printf("FAIL step2 hot-reload +20 score=30\n");
                allOk = false;
            }
            const auto t2 = nextReq();
            auto sub2 = probe.CaptureFrameGpu(t2, kWidth);
            Result<probe::Frame> done2 = sub2 ? probe.CompleteGpuFrame(t2) : Result<probe::Frame>(sub2.GetError());
            if (done2.IsErr() && done2.Code() == ErrorCode::InvalidState) {
                done2 = probe.CompleteGpuFrame(t2);
            }
            if (!done2) {
                printf("FAIL CompleteGpuFrame cap2 code=%u\n", static_cast<unsigned>(done2.Code()));
                allOk = false;
            } else {
                cap2.frame = static_cast<probe::Frame&&>(done2.Value());
                cap2.score = 30;
                Sha256::DigestHex({cap2.frame.png.Data(), cap2.frame.png.Size()}, cap2.pngSha256);
                const bool domOk = cap2.frame.frozenDom.valid && cap2.frame.frozenDom.elements.Size() == 2u &&
                                   StringView(cap2.frame.frozenDom.elements.Data()[0].id) == "score" &&
                                   StringView(cap2.frame.frozenDom.elements.Data()[0].text) == "Score: 30" &&
                                   StringView(cap2.frame.frozenDom.elements.Data()[1].id) == "hit";
                if (domOk) {
                    const auto& se = cap2.frame.frozenDom.elements.Data()[0];
                    const auto& he = cap2.frame.frozenDom.elements.Data()[1];
                    cap2.scoreRect = {se.x, se.y, se.w, se.h};
                    cap2.hitRect = {he.x, he.y, he.w, he.h};
                }
                const auto& m2 = cap2.frame.metrics;
                const bool costOk = m2.sourcePixelBytes == kImageBytes && m2.pngOutputBytes == cap2.frame.png.Size() &&
                                    m2.deviceStagingBytes == kImageBytes &&
                                    m2.peakObservationBytes == kImageBytes + m2.pngOutputBytes + kImageBytes &&
                                    m2.timingsAvailable == (clockFn != nullptr);
                if (!domOk || !costOk || cap2.frame.stateHash != step2.stateHash || cap2.frame.source != sourceKind ||
                    !cap2.frame.gpuReadback || cap2.frame.frameId != 3u || cap2.frame.tick != 3u ||
                    cap2.frame.inputSeq != 6u || cap2.frame.domVersion <= cap1.frame.domVersion ||
                    strcmp(cap0.pngSha256, cap1.pngSha256) == 0 ||
                    strcmp(cap1.pngSha256, cap2.pngSha256) == 0 ||
                    strcmp(cap0.pngSha256, cap2.pngSha256) == 0 || !assertGl("post_cap2")) {
                    printf("FAIL cap2 correlation or distinct PNG SHA-256 domOk=%d costOk=%d\n", int(domOk), int(costOk));
                    allOk = false;
                }
            }
        }

        // ---- Negative 1: Software frame rejection (3 sub-cases) ----
        if (allOk) {
            // 1a. Software Readback-only LocalProbe MUST reject CaptureFrameGpu.
            SoftwareOnlyReadback swOnly;
            probe::LocalProbe swProbe;
            probe::Config swCfg{kSessionId + 10u, kBundleDigest};
            swCfg.pixels = &swOnly;
            swCfg.gpuCapture = nullptr;
            auto swOpen = swProbe.Open(alloc, swCfg, 7u);
            auto swRes = swOpen ? swProbe.CaptureFrameGpu({kSessionId + 10u, 1u, 1u}, kWidth)
                                : Result<uint64_t>(swOpen.GetError());
            negSoftwareOnlyErr = static_cast<uint64_t>(swRes.IsErr() ? swRes.Code() : ErrorCode::Ok);
            if (!swRes.IsErr() || swRes.Code() != ErrorCode::UnsupportedPlatform) {
                printf("FAIL neg1a software-only CaptureFrameGpu\n");
                allOk = false;
            }

            // 1b. GpuCaptureSource reporting SoftwareOffscreen at submit MUST be rejected.
            gpuSrc.ResetFaults();
            gpuSrc.spoofSoftwareSourceOnQuery = true;
            auto r1b = probe.CaptureFrameGpu(nextReq(), kWidth);
            negSoftwareErr = static_cast<uint64_t>(r1b.IsErr() ? r1b.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!r1b.IsErr() || r1b.Code() != ErrorCode::UnsupportedPlatform) {
                printf("FAIL neg1b software source query\n");
                allOk = false;
            }

            // 1c. Spoofed software Pixels returned at poll MUST be rejected.
            gpuSrc.spoofSoftwareOnPoll = true;
            const auto t1c = nextReq();
            auto s1c = probe.CaptureFrameGpu(t1c, kWidth);
            (void)probe.CompleteGpuFrame(t1c);
            auto c1c = s1c ? probe.CompleteGpuFrame(t1c) : Result<probe::Frame>(s1c.GetError());
            negSoftwareSpoofPollErr = static_cast<uint64_t>(c1c.IsErr() ? c1c.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c1c.IsErr() || c1c.Code() != ErrorCode::UnsupportedPlatform) {
                printf("FAIL neg1c spoofed software on poll\n");
                allOk = false;
            }
        }

        // ---- Negative 2: Stale device epoch rejection (live epoch bump + stale readback epoch) ----
        if (allOk) {
            // 2a. Device epoch advances while capture is in flight -> DeviceLost + canceled.
            const auto t2a = nextReq();
            auto s2a = probe.CaptureFrameGpu(t2a, kWidth);
            ++gpuSrc.deviceEpoch;
            auto c2a = s2a ? probe.CompleteGpuFrame(t2a) : Result<probe::Frame>(s2a.GetError());
            negStaleEpochErr = static_cast<uint64_t>(c2a.IsErr() ? c2a.Code() : ErrorCode::Ok);
            if (!c2a.IsErr() || c2a.Code() != ErrorCode::DeviceLost || gpuSrc.activeTaskId != 0u) {
                printf("FAIL neg2a live device epoch bump\n");
                allOk = false;
            }

            // 2b. Poll returns Pixels carrying old deviceEpoch -> DeviceLost.
            gpuSrc.ResetFaults();
            gpuSrc.tamperDeviceEpochDelta = 1u;
            const auto t2b = nextReq();
            auto s2b = probe.CaptureFrameGpu(t2b, kWidth);
            (void)probe.CompleteGpuFrame(t2b);
            auto c2b = s2b ? probe.CompleteGpuFrame(t2b) : Result<probe::Frame>(s2b.GetError());
            negStaleEpochPollErr = static_cast<uint64_t>(c2b.IsErr() ? c2b.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c2b.IsErr() || c2b.Code() != ErrorCode::DeviceLost) {
                printf("FAIL neg2b stale deviceEpoch in Pixels\n");
                allOk = false;
            }
        }

        // ---- Negative 3: Missing readback rejection (SupportsReadback=false + empty RGBA) ----
        if (allOk) {
            gpuSrc.ResetFaults();
            gpuSrc.forceUnsupportedReadback = true;
            auto r3a = probe.CaptureFrameGpu(nextReq(), kWidth);
            negMissingReadbackErr = static_cast<uint64_t>(r3a.IsErr() ? r3a.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!r3a.IsErr() || r3a.Code() != ErrorCode::UnsupportedPlatform) {
                printf("FAIL neg3a SupportsReadback=false\n");
                allOk = false;
            }

            gpuSrc.returnEmptyRgbaOnPoll = true;
            const auto t3b = nextReq();
            auto s3b = probe.CaptureFrameGpu(t3b, kWidth);
            (void)probe.CompleteGpuFrame(t3b);
            auto c3b = s3b ? probe.CompleteGpuFrame(t3b) : Result<probe::Frame>(s3b.GetError());
            negEmptyRgbaErr = static_cast<uint64_t>(c3b.IsErr() ? c3b.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c3b.IsErr() || c3b.Code() != ErrorCode::InvalidArgument) {
                printf("FAIL neg3b empty RGBA on poll\n");
                allOk = false;
            }
        }

        // ---- Negative 4: Cross-session / cross-match splicing & correlation mismatch rejection ----
        if (allOk) {
            // 4a. Tampered sessionId -> CrossContext.
            gpuSrc.ResetFaults();
            gpuSrc.tamperSessionIdDelta = 1u;
            const auto t4a = nextReq();
            auto s4a = probe.CaptureFrameGpu(t4a, kWidth);
            (void)probe.CompleteGpuFrame(t4a);
            auto c4a = s4a ? probe.CompleteGpuFrame(t4a) : Result<probe::Frame>(s4a.GetError());
            negCrossSessionErr = static_cast<uint64_t>(c4a.IsErr() ? c4a.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c4a.IsErr() || c4a.Code() != ErrorCode::CrossContext) {
                printf("FAIL neg4a cross-session splice\n");
                allOk = false;
            }

            // 4b. Tampered worldEpoch -> CrossContext.
            gpuSrc.tamperWorldEpochDelta = 1u;
            const auto t4b = nextReq();
            auto s4b = probe.CaptureFrameGpu(t4b, kWidth);
            (void)probe.CompleteGpuFrame(t4b);
            auto c4b = s4b ? probe.CompleteGpuFrame(t4b) : Result<probe::Frame>(s4b.GetError());
            negCrossEpochErr = static_cast<uint64_t>(c4b.IsErr() ? c4b.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c4b.IsErr() || c4b.Code() != ErrorCode::CrossContext) {
                printf("FAIL neg4b cross-epoch splice\n");
                allOk = false;
            }

            // 4c. Tampered domVersion / simTick -> VersionMismatch.
            gpuSrc.tamperDomVersionDelta = 1u;
            const auto t4c = nextReq();
            auto s4c = probe.CaptureFrameGpu(t4c, kWidth);
            (void)probe.CompleteGpuFrame(t4c);
            auto c4c = s4c ? probe.CompleteGpuFrame(t4c) : Result<probe::Frame>(s4c.GetError());
            negMismatchDomErr = static_cast<uint64_t>(c4c.IsErr() ? c4c.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c4c.IsErr() || c4c.Code() != ErrorCode::VersionMismatch) {
                printf("FAIL neg4c domVersion mismatch\n");
                allOk = false;
            }

            gpuSrc.tamperTickDelta = 1u;
            const auto t4d = nextReq();
            auto s4d = probe.CaptureFrameGpu(t4d, kWidth);
            (void)probe.CompleteGpuFrame(t4d);
            auto c4d = s4d ? probe.CompleteGpuFrame(t4d) : Result<probe::Frame>(s4d.GetError());
            negMismatchTickErr = static_cast<uint64_t>(c4d.IsErr() ? c4d.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (!c4d.IsErr() || c4d.Code() != ErrorCode::VersionMismatch) {
                printf("FAIL neg4d simTick mismatch\n");
                allOk = false;
            }

            // 4e. ResetWithSeed while GPU capture is pending -> cancels capture and rejects old ticket.
            const auto t4e = nextReq();
            auto s4e = probe.CaptureFrameGpu(t4e, kWidth);
            auto rst = probe.ResetWithSeed(nextReq(), 99u);
            auto c4e = (s4e && rst) ? probe.CompleteGpuFrame(t4e) : Result<probe::Frame>(Error{ErrorCode::InternalError});
            negCrossResetErr = static_cast<uint64_t>(c4e.IsErr() ? c4e.Code() : ErrorCode::Ok);
            if (!c4e.IsErr() || c4e.Code() != ErrorCode::InvalidHandle || gpuSrc.activeTaskId != 0u) {
                printf("FAIL neg4e cross-reset ticket rejection\n");
                allOk = false;
            }

            // 4f. Same-epoch duplicate frame rejection across ResetWithSeed + post-DeviceLost new-epoch frame 1 recovery!
            gpuSrc.ResetFaults();
            gpuSrc.deviceEpoch = positiveDeviceEpoch; // same epoch as cap2 (frameId=3)
            gpuSrc.submittedFrameId = 2u;             // next submit attempts duplicate frameId=3 on same epoch!
            auto dupRes = probe.CaptureFrameGpu(nextReq(), kWidth);
            negDuplicateFrameErr = static_cast<uint64_t>(dupRes.IsErr() ? dupRes.Code() : ErrorCode::Ok);
            if (!dupRes.IsErr() || dupRes.Code() != ErrorCode::InvalidState || gpuSrc.activeTaskId != 0u) {
                printf("FAIL neg4f same-epoch duplicate frame rejection code=%u\n",
                       static_cast<unsigned>(negDuplicateFrameErr));
                allOk = false;
            }
            // DeviceLost -> new deviceEpoch accepts frameId=1!
            gpuSrc.deviceEpoch = positiveDeviceEpoch + 2u;
            gpuSrc.submittedFrameId = 0u;
            const auto tRec = nextReq();
            auto sRec = probe.CaptureFrameGpu(tRec, kWidth);
            (void)probe.CompleteGpuFrame(tRec);
            auto cRec = sRec ? probe.CompleteGpuFrame(tRec) : Result<probe::Frame>(sRec.GetError());
            newEpochFrame1Accepted = cRec.IsOk() && cRec.Value().deviceEpoch == positiveDeviceEpoch + 2u &&
                                     cRec.Value().frameId == 1u;
            if (!newEpochFrame1Accepted || !assertGl("post_neg4")) {
                printf("FAIL neg4f new-epoch frame 1 recovery\n");
                allOk = false;
            }
        }

        // ---- Negative 5 (Round 10): Width bounds, zero epoch, busy overlap, wrong ticket, tampered frameId/inputSeq,
        //      truncated RGBA, readback poll-timeout cancellation, and presentedFrameId=0 rejection ----
        if (allOk) {
            gpuSrc.ResetFaults();
            // 5a. Width bounds: 0, > kMaxCaptureDimension, and narrower than kWidth.
            auto r5a0 = probe.CaptureFrameGpu(nextReq(), 0u);
            negZeroWidthErr = static_cast<uint64_t>(r5a0.IsErr() ? r5a0.Code() : ErrorCode::Ok);
            auto r5a1 = probe.CaptureFrameGpu(nextReq(), probe::kMaxCaptureDimension + 1u);
            negOversizedWidthErr = static_cast<uint64_t>(r5a1.IsErr() ? r5a1.Code() : ErrorCode::Ok);
            auto r5a2 = probe.CaptureFrameGpu(nextReq(), 128u);
            negNarrowWidthErr = static_cast<uint64_t>(r5a2.IsErr() ? r5a2.Code() : ErrorCode::Ok);
            if (r5a0.Code() != ErrorCode::InvalidArgument || r5a1.Code() != ErrorCode::InvalidArgument ||
                r5a2.Code() != ErrorCode::InvalidArgument || gpuSrc.activeTaskId != 0u) {
                printf("FAIL neg5a width bounds zero=%llu over=%llu narrow=%llu\n",
                       static_cast<unsigned long long>(negZeroWidthErr),
                       static_cast<unsigned long long>(negOversizedWidthErr),
                       static_cast<unsigned long long>(negNarrowWidthErr));
                allOk = false;
            }

            // 5b. Zero device epoch rejected fail-closed with DeviceLost.
            const uint64_t savedEpoch = gpuSrc.deviceEpoch;
            gpuSrc.deviceEpoch = 0u;
            auto r5b = probe.CaptureFrameGpu(nextReq(), kWidth);
            negZeroDeviceEpochErr = static_cast<uint64_t>(r5b.IsErr() ? r5b.Code() : ErrorCode::Ok);
            gpuSrc.deviceEpoch = savedEpoch;
            if (r5b.Code() != ErrorCode::DeviceLost || gpuSrc.activeTaskId != 0u) {
                printf("FAIL neg5b zero deviceEpoch code=%llu\n", static_cast<unsigned long long>(negZeroDeviceEpochErr));
                allOk = false;
            }

            // 5c. Overlapping busy CaptureFrameGpu + wrong ticket CompleteGpuFrame must not corrupt active capture.
            const auto t5c = nextReq();
            auto s5c = probe.CaptureFrameGpu(t5c, kWidth);
            auto rBusy = s5c ? probe.CaptureFrameGpu(nextReq(), kWidth) : Result<uint64_t>(s5c.GetError());
            negBusyInFlightErr = static_cast<uint64_t>(rBusy.IsErr() ? rBusy.Code() : ErrorCode::Ok);
            const probe::Request bogusTicket{kSessionId, probe.Info().worldEpoch, t5c.requestId + 9999u};
            auto rWrong = probe.CompleteGpuFrame(bogusTicket);
            negWrongTicketErr = static_cast<uint64_t>(rWrong.IsErr() ? rWrong.Code() : ErrorCode::Ok);
            (void)probe.CompleteGpuFrame(t5c);
            auto c5c = s5c ? probe.CompleteGpuFrame(t5c) : Result<probe::Frame>(s5c.GetError());
            if (!s5c || rBusy.Code() != ErrorCode::InvalidState || rWrong.Code() != ErrorCode::InvalidHandle || !c5c) {
                printf("FAIL neg5c busy/wrong-ticket busy=%llu wrong=%llu complete=%d\n",
                       static_cast<unsigned long long>(negBusyInFlightErr),
                       static_cast<unsigned long long>(negWrongTicketErr), int(c5c.IsOk()));
                allOk = false;
            }

            // 5d. Tampered frameId on poll -> VersionMismatch.
            gpuSrc.ResetFaults();
            gpuSrc.tamperFrameIdDelta = 1u;
            const auto t5d = nextReq();
            auto s5d = probe.CaptureFrameGpu(t5d, kWidth);
            (void)probe.CompleteGpuFrame(t5d);
            auto c5d = s5d ? probe.CompleteGpuFrame(t5d) : Result<probe::Frame>(s5d.GetError());
            negTamperedFrameIdErr = static_cast<uint64_t>(c5d.IsErr() ? c5d.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (c5d.Code() != ErrorCode::VersionMismatch) {
                printf("FAIL neg5d tampered frameId code=%llu\n", static_cast<unsigned long long>(negTamperedFrameIdErr));
                allOk = false;
            }

            // 5e. Tampered inputSeq on poll -> VersionMismatch.
            gpuSrc.tamperInputSeqDelta = 1u;
            const auto t5e = nextReq();
            auto s5e = probe.CaptureFrameGpu(t5e, kWidth);
            (void)probe.CompleteGpuFrame(t5e);
            auto c5e = s5e ? probe.CompleteGpuFrame(t5e) : Result<probe::Frame>(s5e.GetError());
            negTamperedInputSeqErr = static_cast<uint64_t>(c5e.IsErr() ? c5e.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (c5e.Code() != ErrorCode::VersionMismatch) {
                printf("FAIL neg5e tampered inputSeq code=%llu\n", static_cast<unsigned long long>(negTamperedInputSeqErr));
                allOk = false;
            }

            // 5f. Truncated RGBA buffer on poll -> InvalidArgument.
            gpuSrc.returnTruncatedRgbaOnPoll = true;
            const auto t5f = nextReq();
            auto s5f = probe.CaptureFrameGpu(t5f, kWidth);
            (void)probe.CompleteGpuFrame(t5f);
            auto c5f = s5f ? probe.CompleteGpuFrame(t5f) : Result<probe::Frame>(s5f.GetError());
            negTruncatedRgbaErr = static_cast<uint64_t>(c5f.IsErr() ? c5f.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (c5f.Code() != ErrorCode::InvalidArgument) {
                printf("FAIL neg5f truncated RGBA code=%llu\n", static_cast<unsigned long long>(negTruncatedRgbaErr));
                allOk = false;
            }

            // 5g. Readback poll-timeout expiration (> kMaxReadbackPolls) -> Canceled + automatic CancelGpuCapture.
            gpuSrc.forcePendingForeverOnPoll = true;
            const auto t5g = nextReq();
            auto s5g = probe.CaptureFrameGpu(t5g, kWidth);
            Result<probe::Frame> c5g = s5g ? Result<probe::Frame>(Error{ErrorCode::InvalidState})
                                           : Result<probe::Frame>(s5g.GetError());
            for (unsigned p = 0u; s5g && p <= probe::kMaxReadbackPolls; ++p) {
                c5g = probe.CompleteGpuFrame(t5g);
                if (c5g.IsOk() || c5g.Code() != ErrorCode::InvalidState) {
                    break;
                }
            }
            negPollTimeoutCancelErr = static_cast<uint64_t>(c5g.IsErr() ? c5g.Code() : ErrorCode::Ok);
            gpuSrc.ResetFaults();
            if (c5g.Code() != ErrorCode::Canceled || gpuSrc.activeTaskId != 0u) {
                printf("FAIL neg5g poll timeout cancel code=%llu active=%llu\n",
                       static_cast<unsigned long long>(negPollTimeoutCancelErr),
                       static_cast<unsigned long long>(gpuSrc.activeTaskId));
                allOk = false;
            }

            // 5h. CapturePresentedFrameGpu with presentedFrameId=0 rejected with InvalidState.
            auto r5h = probe.CapturePresentedFrameGpu(nextReq(), kWidth, 0u);
            negPresentedZeroErr = static_cast<uint64_t>(r5h.IsErr() ? r5h.Code() : ErrorCode::Ok);
            if (r5h.Code() != ErrorCode::InvalidState) {
                printf("FAIL neg5h presentedFrameId=0 code=%llu\n", static_cast<unsigned long long>(negPresentedZeroErr));
                allOk = false;
            }

            // Verify probe ObservationStats accounting after positive + negative + canceled captures.
            const probe::ObservationStats st = probe.Stats();
            observationStatsOk = (st.inFlightCaptures == 0u) && (st.completedCaptures >= 5u) &&
                                 (st.canceledCaptures >= 1u) && (st.failedCaptures >= 10u) &&
                                 (st.peakObservationBytes >= 2u * kImageBytes);
            if (!observationStatsOk || !assertGl("post_neg5")) {
                printf("FAIL neg5 observation stats inFlight=%u completed=%llu canceled=%llu failed=%llu\n",
                       st.inFlightCaptures, static_cast<unsigned long long>(st.completedCaptures),
                       static_cast<unsigned long long>(st.canceledCaptures),
                       static_cast<unsigned long long>(st.failedCaptures));
                allOk = false;
            }
        }
    }

    // ---- Round 10 Deterministic Multi-Frame Parity Replay (3 live WebGL2 GPU frames vs cap0/cap1/cap2) ----
    if (allOk) {
        gpuSrc.ResetFaults();
        gpuSrc.deviceEpoch = positiveDeviceEpoch + 10u;
        gpuSrc.submittedFrameId = 0u;
        probe::LocalProbe replayProbe;
        probe::Config rcfg{kSessionId + 100u, kBundleDigest};
        rcfg.profile = probe::BuildProfile::Development;
        rcfg.local = true;
        rcfg.dom = &dom;
        rcfg.pixels = nullptr;
        rcfg.gpuCapture = &gpuSrc;
        rcfg.buildId = "probe08-webgl2-v1";
        rcfg.clockNs = clockFn;
        uint64_t rSeq = 0u;
        auto nextR = [&]() -> probe::Request { return {kSessionId + 100u, replayProbe.Info().worldEpoch, ++rSeq}; };
        auto captureNow = [&](probe::Frame& outFrame) -> bool {
            const auto t = nextR();
            auto s = replayProbe.CaptureFrameGpu(t, kWidth);
            Result<probe::Frame> d = s ? replayProbe.CompleteGpuFrame(t) : Result<probe::Frame>(s.GetError());
            if (d.IsErr() && d.Code() == ErrorCode::InvalidState) {
                d = replayProbe.CompleteGpuFrame(t);
            }
            if (!d) {
                return false;
            }
            outFrame = static_cast<probe::Frame&&>(d.Value());
            return true;
        };

        bool rOk = replayProbe.Open(alloc, rcfg, 42u).IsOk();
        if (rOk) {
            probe::FileUpdate f10{"res://patch/game.das", kRulePlus10};
            const auto rq = nextR();
            auto st = replayProbe.HotReload(rq, replayProbe.Info().bundleDigest, {&f10, 1u});
            auto cm = st ? replayProbe.CommitBoundary(rq) : st;
            rOk = cm.IsOk() && cm.Value().committed;
        }
        probe::Frame rf0{0u, 0u, 0u, 0u, Array<uint8_t>(alloc)};
        probe::Frame rf1{0u, 0u, 0u, 0u, Array<uint8_t>(alloc)};
        probe::Frame rf2{0u, 0u, 0u, 0u, Array<uint8_t>(alloc)};
        char sha0[65]{}, sha1[65]{}, sha2[65]{};
        if (rOk) {
            rOk = captureNow(rf0) && assertGl("post_parity0");
        }
        if (rOk) {
            Sha256::DigestHex({rf0.png.Data(), rf0.png.Size()}, sha0);
            const probe::Injection click1{1u, probe::Action::Click, dom.lastHitRect.CenterX(), dom.lastHitRect.CenterY()};
            auto i1 = replayProbe.InjectInput(nextR(), {&click1, 1u});
            auto s1 = replayProbe.StepHeadless(nextR(), 1u);
            auto sn1 = replayProbe.InspectSceneJson(nextR());
            rOk = i1.IsOk() && s1.ok && sn1.IsOk();
            if (rOk) {
                const auto t1 = nextR();
                auto sub1 = replayProbe.CaptureFrameGpu(t1, kWidth);
                Result<probe::Frame> d1 = sub1 ? replayProbe.CompleteGpuFrame(t1) : Result<probe::Frame>(sub1.GetError());
                auto extra = replayProbe.StepHeadless(nextR(), 1u);
                if (extra.ok && d1.IsErr() && d1.Code() == ErrorCode::InvalidState) {
                    d1 = replayProbe.CompleteGpuFrame(t1);
                }
                if (d1.IsOk()) {
                    rf1 = static_cast<probe::Frame&&>(d1.Value());
                    Sha256::DigestHex({rf1.png.Data(), rf1.png.Size()}, sha1);
                    rOk = assertGl("post_parity1");
                } else {
                    rOk = false;
                }
            }
        }
        if (rOk) {
            probe::FileUpdate f20{"res://patch/game.das", kRulePlus20};
            const auto rq2 = nextR();
            auto st2 = replayProbe.HotReload(rq2, replayProbe.Info().bundleDigest, {&f20, 1u});
            auto cm2 = st2 ? replayProbe.CommitBoundary(rq2) : st2;
            const probe::Injection click2{3u, probe::Action::Click, dom.lastHitRect.CenterX(), dom.lastHitRect.CenterY()};
            auto i2 = replayProbe.InjectInput(nextR(), {&click2, 1u});
            auto s2 = replayProbe.StepHeadless(nextR(), 1u);
            auto sn2 = replayProbe.InspectSceneJson(nextR());
            rOk = cm2.IsOk() && cm2.Value().committed && i2.IsOk() && s2.ok && sn2.IsOk() && captureNow(rf2) &&
                  assertGl("post_parity2");
            if (rOk) {
                Sha256::DigestHex({rf2.png.Data(), rf2.png.Size()}, sha2);
            }
        }
        const probe::ObservationStats rst = replayProbe.Stats();
        multiFrameParity3x = rOk && rst.inFlightCaptures == 0u && rst.completedCaptures == 3u &&
                             rst.canceledCaptures == 0u && rst.failedCaptures == 0u &&
                             rf0.stateHash == cap0.frame.stateHash && rf1.stateHash == cap1.frame.stateHash &&
                             rf2.stateHash == cap2.frame.stateHash &&
                             strcmp(sha0, cap0.pngSha256) == 0 && strcmp(sha1, cap1.pngSha256) == 0 &&
                             strcmp(sha2, cap2.pngSha256) == 0;
        if (!multiFrameParity3x) {
            printf("FAIL multiFrameParity3x rOk=%d\n", int(rOk));
            allOk = false;
        }
    }

    // ---- Round 10 Zero-Leak Resource Teardown -> Re-Init -> Parity Capture -> Final Teardown Cycle ----
    gpuSrc.DestroyResources();
    dom.Shutdown();
    (void)device.WaitIdle();
    device.Poll();
    lifecycleCycle1Clean = CheckDeviceCleanTagged(device, "cycle1_teardown") && assertGl("cycle1_teardown");
    if (!lifecycleCycle1Clean) {
        printf("FAIL lifecycleCycle1Clean\n");
        allOk = false;
    }

    if (allOk) {
        bool reinitOk = dom.Init(alloc, &device) && gpuSrc.InitResources() && assertGl("cycle2_init");
        if (reinitOk) {
            gpuSrc.ResetFaults();
            gpuSrc.deviceEpoch = positiveDeviceEpoch + 20u;
            gpuSrc.submittedFrameId = 0u;
            probe::LocalProbe cycProbe;
            probe::Config ccfg{kSessionId + 200u, kBundleDigest};
            ccfg.profile = probe::BuildProfile::Development;
            ccfg.local = true;
            ccfg.dom = &dom;
            ccfg.pixels = nullptr;
            ccfg.gpuCapture = &gpuSrc;
            ccfg.buildId = "probe08-webgl2-v1";
            ccfg.clockNs = clockFn;
            reinitOk = cycProbe.Open(alloc, ccfg, 42u).IsOk();
            if (reinitOk) {
                const probe::Request rq{kSessionId + 200u, cycProbe.Info().worldEpoch, 1u};
                probe::FileUpdate f10{"res://patch/game.das", kRulePlus10};
                auto st = cycProbe.HotReload(rq, cycProbe.Info().bundleDigest, {&f10, 1u});
                auto cm = st ? cycProbe.CommitBoundary(rq) : st;
                const probe::Request tc{kSessionId + 200u, cycProbe.Info().worldEpoch, 2u};
                auto s = (cm && cm.Value().committed) ? cycProbe.CaptureFrameGpu(tc, kWidth)
                                                      : Result<uint64_t>(Error{ErrorCode::InternalError});
                Result<probe::Frame> d = s ? cycProbe.CompleteGpuFrame(tc) : Result<probe::Frame>(s.GetError());
                if (d.IsErr() && d.Code() == ErrorCode::InvalidState) {
                    d = cycProbe.CompleteGpuFrame(tc);
                }
                if (d.IsOk()) {
                    char cycSha[65]{};
                    Sha256::DigestHex({d.Value().png.Data(), d.Value().png.Size()}, cycSha);
                    lifecycleCycle2Parity = (strcmp(cycSha, cap0.pngSha256) == 0) &&
                                            (d.Value().stateHash == cap0.frame.stateHash) &&
                                            assertGl("cycle2_capture");
                }
            }
        }
        gpuSrc.DestroyResources();
        dom.Shutdown();
        (void)device.WaitIdle();
        device.Poll();
        if (!lifecycleCycle2Parity || !assertGl("cycle2_teardown")) {
            printf("FAIL lifecycleCycle2Parity\n");
            allOk = false;
        }
    }

    // Serialize JSON report compatible with tools/qa_cli/nova_qa.py verify-gpu-capture.
    const StringView srcName = probe::CaptureSourceName(sourceKind);
    JsonOut j(alloc);
    j.Raw("{\"ok\":");
    j.Bool(allOk);
    j.Raw(",\"leaks\":0,\"sessionId\":");
    j.U64(positiveSessionId);
    j.Raw(",\"worldEpoch\":");
    j.U64(positiveWorldEpoch);
    j.Raw(",\"deviceEpoch\":");
    j.U64(positiveDeviceEpoch);
    j.Raw(",\"captureSource\":");
    j.Str(srcName);
    j.Raw(",\"adapter\":");
    j.Str(adapterName);
    j.Raw(",\"captures\":[");
    const RecordedCapture* caps[3] = {&cap0, &cap1, &cap2};
    for (unsigned i = 0u; i < 3u; ++i) {
        if (i > 0u) {
            j.Raw(",");
        }
        const RecordedCapture& c = *caps[i];
        j.Raw("{\"captureSource\":");
        j.Str(probe::CaptureSourceName(c.frame.source));
        j.Raw(",\"gpuReadback\":");
        j.Bool(c.frame.gpuReadback);
        j.Raw(",\"fabricatedPixels\":false,\"captureStatus\":\"captured_gpu\",\"adapter\":");
        j.Str(adapterName);
        j.Raw(",\"sessionId\":");
        j.U64(c.frame.sessionId);
        j.Raw(",\"worldEpoch\":");
        j.U64(c.frame.worldEpoch);
        j.Raw(",\"deviceEpoch\":");
        j.U64(c.frame.deviceEpoch);
        j.Raw(",\"gpuFrameId\":");
        j.U64(c.frame.frameId);
        j.Raw(",\"submittedFrameId\":");
        j.U64(c.frame.frameId);
        j.Raw(",\"simTick\":");
        j.U64(c.frame.tick);
        j.Raw(",\"inputSeq\":");
        j.U64(c.frame.inputSeq);
        j.Raw(",\"domVersion\":");
        j.U64(c.frame.domVersion);
        j.Raw(",\"stateHash\":");
        j.U64(c.frame.stateHash);
        j.Raw(",\"frozenScoreText\":");
        j.Str(c.frame.frozenDom.elements.Size() > 0u ? StringView(c.frame.frozenDom.elements.Data()[0].text)
                                                     : StringView{});
        j.Raw(",\"observationMetrics\":{\"sourcePixelBytes\":");
        j.U64(c.frame.metrics.sourcePixelBytes);
        j.Raw(",\"pngOutputBytes\":");
        j.U64(c.frame.metrics.pngOutputBytes);
        j.Raw(",\"deviceStagingBytes\":");
        j.U64(c.frame.metrics.deviceStagingBytes);
        j.Raw(",\"peakObservationBytes\":");
        j.U64(c.frame.metrics.peakObservationBytes);
        j.Raw(",\"pollCount\":");
        j.U64(c.frame.metrics.pollCount);
        j.Raw(",\"timingsAvailable\":");
        j.Bool(c.frame.metrics.timingsAvailable);
        j.Raw(",\"submitDurationNs\":");
        j.U64(c.frame.metrics.submitDurationNs);
        j.Raw(",\"waitDurationNs\":");
        j.U64(c.frame.metrics.waitDurationNs);
        j.Raw(",\"encodeDurationNs\":");
        j.U64(c.frame.metrics.encodeDurationNs);
        j.Raw("},\"score\":");
        j.I32(c.score);
        j.Raw(",\"scoreRect\":[");
        j.I32(c.scoreRect.x);
        j.Raw(",");
        j.I32(c.scoreRect.y);
        j.Raw(",");
        j.I32(c.scoreRect.width);
        j.Raw(",");
        j.I32(c.scoreRect.height);
        j.Raw("],\"domHitBox\":{\"id\":\"hit\",\"rect\":[");
        j.I32(c.hitRect.x);
        j.Raw(",");
        j.I32(c.hitRect.y);
        j.Raw(",");
        j.I32(c.hitRect.width);
        j.Raw(",");
        j.I32(c.hitRect.height);
        j.Raw("],\"visible\":true,\"clickable\":true},\"sceneSnapshot\":{\"sessionId\":");
        j.U64(c.frame.sessionId);
        j.Raw(",\"worldEpoch\":");
        j.U64(c.frame.worldEpoch);
        j.Raw(",\"simTick\":");
        j.U64(c.frame.tick);
        j.Raw(",\"inputSeq\":");
        j.U64(c.frame.inputSeq);
        j.Raw(",\"domVersion\":");
        j.U64(c.frame.domVersion);
        j.Raw(",\"stateHash\":");
        j.U64(c.frame.stateHash);
        j.Raw(",\"frozenScoreText\":");
        j.Str(c.frame.frozenDom.elements.Size() > 0u ? StringView(c.frame.frozenDom.elements.Data()[0].text)
                                                     : StringView{});
        j.Raw(",\"observationMetrics\":{\"sourcePixelBytes\":");
        j.U64(c.frame.metrics.sourcePixelBytes);
        j.Raw(",\"pngOutputBytes\":");
        j.U64(c.frame.metrics.pngOutputBytes);
        j.Raw(",\"deviceStagingBytes\":");
        j.U64(c.frame.metrics.deviceStagingBytes);
        j.Raw(",\"peakObservationBytes\":");
        j.U64(c.frame.metrics.peakObservationBytes);
        j.Raw(",\"pollCount\":");
        j.U64(c.frame.metrics.pollCount);
        j.Raw(",\"timingsAvailable\":");
        j.Bool(c.frame.metrics.timingsAvailable);
        j.Raw(",\"submitDurationNs\":");
        j.U64(c.frame.metrics.submitDurationNs);
        j.Raw(",\"waitDurationNs\":");
        j.U64(c.frame.metrics.waitDurationNs);
        j.Raw(",\"encodeDurationNs\":");
        j.U64(c.frame.metrics.encodeDurationNs);
        j.Raw("},\"score\":");
        j.I32(c.score);
        j.Raw("},\"pixels\":{\"sha256\":");
        j.Str(c.pngSha256);
        j.Raw(",\"pngHex\":");
        j.Hex({c.frame.png.Data(), c.frame.png.Size()});
        j.Raw("}}");
    }
    j.Raw("],\"negatives\":{");
    j.Raw("\"softwareOnlyCode\":");
    j.U64(negSoftwareOnlyErr);
    j.Raw(",\"softwareSourceCode\":");
    j.U64(negSoftwareErr);
    j.Raw(",\"softwareSpoofPollCode\":");
    j.U64(negSoftwareSpoofPollErr);
    j.Raw(",\"staleEpochBumpCode\":");
    j.U64(negStaleEpochErr);
    j.Raw(",\"staleEpochPollCode\":");
    j.U64(negStaleEpochPollErr);
    j.Raw(",\"missingReadbackCode\":");
    j.U64(negMissingReadbackErr);
    j.Raw(",\"emptyRgbaCode\":");
    j.U64(negEmptyRgbaErr);
    j.Raw(",\"crossResetCode\":");
    j.U64(negCrossResetErr);
    j.Raw(",\"crossSessionCode\":");
    j.U64(negCrossSessionErr);
    j.Raw(",\"crossEpochCode\":");
    j.U64(negCrossEpochErr);
    j.Raw(",\"mismatchDomCode\":");
    j.U64(negMismatchDomErr);
    j.Raw(",\"mismatchTickCode\":");
    j.U64(negMismatchTickErr);
    j.Raw(",\"duplicateFrameCode\":");
    j.U64(negDuplicateFrameErr);
    j.Raw(",\"newEpochFrame1Accepted\":");
    j.Bool(newEpochFrame1Accepted);
    j.Raw("},\"r10Hardening\":{\"zeroWidthCode\":");
    j.U64(negZeroWidthErr);
    j.Raw(",\"oversizedWidthCode\":");
    j.U64(negOversizedWidthErr);
    j.Raw(",\"narrowWidthCode\":");
    j.U64(negNarrowWidthErr);
    j.Raw(",\"zeroDeviceEpochCode\":");
    j.U64(negZeroDeviceEpochErr);
    j.Raw(",\"busyInFlightCode\":");
    j.U64(negBusyInFlightErr);
    j.Raw(",\"wrongTicketCode\":");
    j.U64(negWrongTicketErr);
    j.Raw(",\"tamperedFrameIdCode\":");
    j.U64(negTamperedFrameIdErr);
    j.Raw(",\"tamperedInputSeqCode\":");
    j.U64(negTamperedInputSeqErr);
    j.Raw(",\"truncatedRgbaCode\":");
    j.U64(negTruncatedRgbaErr);
    j.Raw(",\"pollTimeoutCancelCode\":");
    j.U64(negPollTimeoutCancelErr);
    j.Raw(",\"presentedZeroCode\":");
    j.U64(negPresentedZeroErr);
    j.Raw(",\"multiFrameParity3x\":");
    j.Bool(multiFrameParity3x);
    j.Raw(",\"lifecycleCycle1Clean\":");
    j.Bool(lifecycleCycle1Clean);
    j.Raw(",\"lifecycleCycle2Parity\":");
    j.Bool(lifecycleCycle2Parity);
    j.Raw(",\"observationStatsOk\":");
    j.Bool(observationStatsOk);
    j.Raw("}}");

    gpuSrc.DestroyResources();
    dom.Shutdown();
    (void)device.WaitIdle();
    device.Poll();

    if (!j.ok || !CheckDeviceClean(device)) {
        return false;
    }
    outReportJson = static_cast<String&&>(j.buf);
    return allOk;
}

} // namespace nova::probe08_gpu
