#pragma once

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "canvas_composer.hpp"
#include "commands/command_encoder.hpp"
#include "data03_autobind.hpp"
#include <emscripten/stack.h>
#include "device/device_base.hpp"
#include "glyph_atlas.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "ui_mesh_shaders.hpp"
#include "ui_system.hpp"

namespace nova::data03 {

inline constexpr uint32_t kWidth = 512u;
inline constexpr uint32_t kHeight = 256u;
inline constexpr uint32_t kImageBytes = kWidth * kHeight * 4u;
inline constexpr uint32_t kFrameCount = 4u;

static_assert(kWidth == 512u && kHeight == 256u);
static_assert(static_cast<uint64_t>(kWidth) * static_cast<uint64_t>(kHeight) * 4ull ==
              static_cast<uint64_t>(kImageBytes));
static_assert(kFrameCount == 4u);

inline HeapAllocator gHeap;
inline uint8_t gFrames[kFrameCount][kImageBytes]{};
inline uint8_t gParityScratchFrame[kImageBytes]{};

inline bool CheckResult(Result<void> result, const char* context) noexcept {
    if (result.IsOk()) {
        return true;
    }
    const Error& err = result.GetError();
    printf("error context=%s code=%u position=%u msg=%.*s\n", context, static_cast<unsigned>(err.code), err.position,
           static_cast<int>(err.message.Size()), err.message.Data() ? err.message.Data() : "");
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

inline bool CheckHeapClean() noexcept {
    const uint64_t invalid = gHeap.InvalidDeallocationCount() + gHeap.CrossContextDeallocationCount();
    printf("leaks=%llu bytes=%llu invalid=%llu\n", static_cast<unsigned long long>(gHeap.ActiveCount()),
           static_cast<unsigned long long>(gHeap.ActiveBytes()),
           static_cast<unsigned long long>(invalid));
    return gHeap.ActiveCount() == 0u && gHeap.ActiveBytes() == 0u && invalid == 0u;
}

// Self-contained zero-STL SHA-256 for RGBA8 frame digest verification.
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
        if (outHex == nullptr) {
            return;
        }
        const size_t n = (data.Data() != nullptr) ? data.Size() : 0u;
        uint32_t state[8] = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
        };
        uint8_t tail[128]{};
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

    // NIST FIPS 180-4 known-answer self-check for empty string and "abc".
    [[nodiscard]] static bool SelfTest() noexcept {
        char hexEmpty[65]{};
        DigestHex(Span<const uint8_t>(nullptr, 0u), hexEmpty);
        static constexpr char kExpectedEmpty[] =
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
        if (strcmp(hexEmpty, kExpectedEmpty) != 0) {
            return false;
        }
        const uint8_t abc[3] = {'a', 'b', 'c'};
        char hexAbc[65]{};
        DigestHex(Span<const uint8_t>(abc, 3u), hexAbc);
        static constexpr char kExpectedAbc[] =
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        return strcmp(hexAbc, kExpectedAbc) == 0;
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
    void Rect(const ui::UiRectI& r) noexcept {
        Raw("[");
        I32(r.x);
        Raw(",");
        I32(r.y);
        Raw(",");
        I32(r.width);
        Raw(",");
        I32(r.height);
        Raw("]");
    }
    void Base64(Span<const uint8_t> bytes) noexcept {
        static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        Raw("\"");
        char chunk[256];
        size_t pos = 0u;
        const size_t n = bytes.Size();
        size_t i = 0u;
        while (i < n) {
            const uint32_t b0 = bytes[i++];
            const bool has1 = (i < n);
            const uint32_t b1 = has1 ? bytes[i++] : 0u;
            const bool has2 = (i < n);
            const uint32_t b2 = has2 ? bytes[i++] : 0u;
            const uint32_t triple = (b0 << 16u) | (b1 << 8u) | b2;
            chunk[pos++] = kB64[(triple >> 18u) & 0x3Fu];
            chunk[pos++] = kB64[(triple >> 12u) & 0x3Fu];
            chunk[pos++] = has1 ? kB64[(triple >> 6u) & 0x3Fu] : '=';
            chunk[pos++] = has2 ? kB64[triple & 0x3Fu] : '=';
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

struct SubRectDiff {
    uint32_t diffPixels = 0u;
    uint32_t maxChannelDiff = 0u;
};

inline SubRectDiff DiffSubRect(const uint8_t* a, const uint8_t* b, const ui::UiRectI& rect) noexcept {
    SubRectDiff out{};
    if (a == nullptr || b == nullptr || rect.width <= 0 || rect.height <= 0) {
        return out;
    }
    int64_t x0 = rect.x < 0 ? 0 : static_cast<int64_t>(rect.x);
    int64_t y0 = rect.y < 0 ? 0 : static_cast<int64_t>(rect.y);
    int64_t x1 = static_cast<int64_t>(rect.x) + static_cast<int64_t>(rect.width);
    int64_t y1 = static_cast<int64_t>(rect.y) + static_cast<int64_t>(rect.height);
    if (x0 > static_cast<int64_t>(kWidth)) x0 = static_cast<int64_t>(kWidth);
    if (y0 > static_cast<int64_t>(kHeight)) y0 = static_cast<int64_t>(kHeight);
    if (x1 > static_cast<int64_t>(kWidth)) x1 = static_cast<int64_t>(kWidth);
    if (y1 > static_cast<int64_t>(kHeight)) y1 = static_cast<int64_t>(kHeight);
    if (x0 >= x1 || y0 >= y1) {
        return out;
    }
    for (int64_t y = y0; y < y1; ++y) {
        for (int64_t x = x0; x < x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)) * 4u;
            uint32_t localMax = 0u;
            for (size_t c = 0u; c < 4u; ++c) {
                const uint32_t va = a[idx + c];
                const uint32_t vb = b[idx + c];
                const uint32_t d = va >= vb ? (va - vb) : (vb - va);
                if (d > localMax) localMax = d;
            }
            if (localMax > 0u) {
                ++out.diffPixels;
                if (localMax > out.maxChannelDiff) out.maxChannelDiff = localMax;
            }
        }
    }
    return out;
}

inline SubRectDiff DiffOutsideRect(const uint8_t* a, const uint8_t* b, const ui::UiRectI& excluded) noexcept {
    SubRectDiff out{};
    if (a == nullptr || b == nullptr) {
        return out;
    }
    for (int32_t y = 0; y < static_cast<int32_t>(kHeight); ++y) {
        for (int32_t x = 0; x < static_cast<int32_t>(kWidth); ++x) {
            if (excluded.Contains(x, y)) {
                continue;
            }
            const size_t idx = (static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)) * 4u;
            uint32_t localMax = 0u;
            for (size_t c = 0u; c < 4u; ++c) {
                const uint32_t va = a[idx + c];
                const uint32_t vb = b[idx + c];
                const uint32_t d = va >= vb ? (va - vb) : (vb - va);
                if (d > localMax) localMax = d;
            }
            if (localMax > 0u) {
                ++out.diffPixels;
                if (localMax > out.maxChannelDiff) out.maxChannelDiff = localMax;
            }
        }
    }
    return out;
}

inline uint32_t CountNonSolidPixels(const uint8_t* rgba, const ui::UiRectI& rect,
                                    uint8_t bgR, uint8_t bgG, uint8_t bgB) noexcept {
    if (rgba == nullptr || rect.width <= 0 || rect.height <= 0) {
        return 0u;
    }
    uint32_t count = 0u;
    int64_t x0 = rect.x < 0 ? 0 : static_cast<int64_t>(rect.x);
    int64_t y0 = rect.y < 0 ? 0 : static_cast<int64_t>(rect.y);
    int64_t x1 = static_cast<int64_t>(rect.x) + static_cast<int64_t>(rect.width);
    int64_t y1 = static_cast<int64_t>(rect.y) + static_cast<int64_t>(rect.height);
    if (x0 > static_cast<int64_t>(kWidth)) x0 = static_cast<int64_t>(kWidth);
    if (y0 > static_cast<int64_t>(kHeight)) y0 = static_cast<int64_t>(kHeight);
    if (x1 > static_cast<int64_t>(kWidth)) x1 = static_cast<int64_t>(kWidth);
    if (y1 > static_cast<int64_t>(kHeight)) y1 = static_cast<int64_t>(kHeight);
    if (x0 >= x1 || y0 >= y1) {
        return 0u;
    }
    for (int64_t y = y0; y < y1; ++y) {
        for (int64_t x = x0; x < x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)) * 4u;
            const int32_t dr = static_cast<int32_t>(rgba[idx + 0u]) - static_cast<int32_t>(bgR);
            const int32_t dg = static_cast<int32_t>(rgba[idx + 1u]) - static_cast<int32_t>(bgG);
            const int32_t db = static_cast<int32_t>(rgba[idx + 2u]) - static_cast<int32_t>(bgB);
            if ((dr < 0 ? -dr : dr) > 8 || (dg < 0 ? -dg : dg) > 8 || (db < 0 ? -db : db) > 8) {
                ++count;
            }
        }
    }
    return count;
}

[[nodiscard]] inline bool IsRectInsideViewport(const ui::UiRectI& rect) noexcept {
    if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0) {
        return false;
    }
    const int64_t x1 = static_cast<int64_t>(rect.x) + static_cast<int64_t>(rect.width);
    const int64_t y1 = static_cast<int64_t>(rect.y) + static_cast<int64_t>(rect.height);
    return x1 <= static_cast<int64_t>(kWidth) && y1 <= static_cast<int64_t>(kHeight);
}

// Self-contained zero-STL hardware 2D mesh renderer executing real RmlUi 6.1 Graphics2D/Batcher2D
// PremultipliedAlpha batches (solid panels/buttons + dynamic glyph atlas RGBA8 textures)
// on Chrome WebGL2.
class UiMeshGpuRenderer {
public:
    struct GpuVertex2D {
        float x = 0.0f;
        float y = 0.0f;
        float u = 0.0f;
        float v = 0.0f;
        float r = 1.0f;
        float g = 1.0f;
        float b = 1.0f;
        float a = 1.0f;
    };
    static_assert(sizeof(GpuVertex2D) == 32u);

    struct FrameStats {
        uint32_t batchCount = 0u;
        uint32_t drawCalls = 0u;
        uint32_t meshVertices = 0u;
        uint32_t externalViews = 0u;
        rhi::SubmissionToken token{};
    };

    static constexpr size_t kMaxVertexCapacity = 1u << 20u;

    UiMeshGpuRenderer() noexcept = default;
    ~UiMeshGpuRenderer() { Shutdown(); }
    UiMeshGpuRenderer(const UiMeshGpuRenderer&) = delete;
    UiMeshGpuRenderer& operator=(const UiMeshGpuRenderer&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext alloc, rhi::IDevice* device) noexcept {
        Shutdown();
        if (device == nullptr || alloc.allocate == nullptr || alloc.deallocate == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, "DATA03.Gpu", "null device or allocator", 0u});
        }
        m_alloc = alloc;
        m_device = device;
        m_cpuVerts = Array<GpuVertex2D>(alloc);
        m_batchVertOffsets = Array<uint32_t>(alloc);

        rhi::TextureDesc ctd{};
        ctd.label = StringView("Data03.ColorRT");
        ctd.dimension = rhi::TextureDimension::Dim2D;
        ctd.format = rhi::Format::RGBA8Unorm;
        ctd.extent = rhi::Extent3D{kWidth, kHeight, 1u};
        ctd.mipLevels = 1u;
        ctd.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        Result<void> step = TakeHandle(m_device->CreateTexture(ctd), m_colorTex);
        if (step.IsOk()) {
            rhi::TextureViewDesc cvd{};
            cvd.label = StringView("Data03.ColorView");
            step = TakeHandle(m_device->CreateTextureView(m_colorTex, cvd), m_colorView);
        }

        if (step.IsOk()) {
            rhi::TextureDesc wtd{};
            wtd.label = StringView("Data03.White4x4");
            wtd.dimension = rhi::TextureDimension::Dim2D;
            wtd.format = rhi::Format::RGBA8Unorm;
            wtd.extent = rhi::Extent3D{4u, 4u, 1u};
            wtd.mipLevels = 1u;
            wtd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            step = TakeHandle(m_device->CreateTexture(wtd), m_whiteTex);
        }
        if (step.IsOk()) {
            rhi::TextureViewDesc wvd{};
            wvd.label = StringView("Data03.WhiteView");
            step = TakeHandle(m_device->CreateTextureView(m_whiteTex, wvd), m_whiteView);
        }
        if (step.IsOk()) {
            uint8_t white[4u * 4u * 4u];
            memset(white, 255, sizeof(white));
            step = UploadTextureRGBA8(m_whiteTex, 4u, 4u, Span<const uint8_t>(white, sizeof(white)));
        }

        if (step.IsOk()) {
            rhi::SamplerDesc sd{};
            sd.magFilter = rhi::FilterMode::Nearest;
            sd.minFilter = rhi::FilterMode::Nearest;
            sd.mipmapFilter = rhi::FilterMode::Nearest;
            sd.addressU = rhi::AddressMode::ClampToEdge;
            sd.addressV = rhi::AddressMode::ClampToEdge;
            sd.addressW = rhi::AddressMode::ClampToEdge;
            step = TakeHandle(m_device->CreateSampler(sd), m_sampler);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry entries[2] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(
                m_device->CreateBindGroupLayout(
                    {StringView("Data03.MeshBgl"), 0u, Span<const rhi::BindingLayoutEntry>(entries, 2u)}),
                m_bgl);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                m_device->CreatePipelineLayout(
                    {StringView("Data03.MeshPL"), Span<const rhi::BindGroupLayoutHandle>(&m_bgl, 1u)}),
                m_pipeLayout);
        }

        const OfflineUiMeshShaders shaders = GetOfflineUiMeshShaders();
        if (step.IsOk()) {
            step = TakeHandle(
                m_device->CreateShaderModule({StringView("ui_mesh.vs"), rhi::ShaderStage::Vertex, "main", shaders.vert}),
                m_vs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                m_device->CreateShaderModule({StringView("ui_mesh.fs"), rhi::ShaderStage::Fragment, "main", shaders.frag}),
                m_fs);
        }

        auto makePipe = [&](const char* label, bool premul, rhi::RenderPipelineHandle& outPipe) -> Result<void> {
            const rhi::VertexBufferLayout vb{0u, sizeof(GpuVertex2D), false};
            const rhi::VertexAttribute attrs[2] = {
                {0u, 0u, rhi::VertexFormat::Float32x4, 0u},
                {1u, 0u, rhi::VertexFormat::Float32x4, 16u},
            };
            rhi::ColorTargetState target{};
            target.format = rhi::Format::RGBA8Unorm;
            target.blend.enabled = true;
            target.blend.color = {premul ? rhi::BlendFactor::One : rhi::BlendFactor::SrcAlpha,
                                  rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            target.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

            rhi::RenderPipelineDesc rpd{};
            rpd.label = StringView(label);
            rpd.layout = m_pipeLayout;
            rpd.vertexShader = m_vs;
            rpd.fragmentShader = m_fs;
            rpd.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&vb, 1u);
            rpd.vertexLayout.attributes = Span<const rhi::VertexAttribute>(attrs, 2u);
            rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = rhi::CullMode::None;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
            return TakeHandle(m_device->CreateRenderPipeline(rpd), outPipe);
        };

        if (step.IsOk()) {
            step = makePipe("Data03.MeshPremul", true, m_premulPipeline);
        }
        if (step.IsOk()) {
            step = makePipe("Data03.MeshAlpha", false, m_alphaPipeline);
        }
        if (step.IsErr()) {
            Shutdown();
            return step;
        }
        m_initialized = true;
        return Result<void>::Success();
    }

    [[nodiscard]] bool ShutdownAndVerify() noexcept {
        bool ok = true;
        if (m_device != nullptr) {
            ok = m_device->WaitIdle().IsOk() && ok;
            if (m_vertBuf.IsValid()) { ok = m_device->DestroyBuffer(m_vertBuf).IsOk() && ok; m_vertBuf = {}; }
            if (m_alphaPipeline.IsValid()) { ok = m_device->DestroyRenderPipeline(m_alphaPipeline).IsOk() && ok; m_alphaPipeline = {}; }
            if (m_premulPipeline.IsValid()) { ok = m_device->DestroyRenderPipeline(m_premulPipeline).IsOk() && ok; m_premulPipeline = {}; }
            if (m_fs.IsValid()) { ok = m_device->DestroyShaderModule(m_fs).IsOk() && ok; m_fs = {}; }
            if (m_vs.IsValid()) { ok = m_device->DestroyShaderModule(m_vs).IsOk() && ok; m_vs = {}; }
            if (m_pipeLayout.IsValid()) { ok = m_device->DestroyPipelineLayout(m_pipeLayout).IsOk() && ok; m_pipeLayout = {}; }
            if (m_bgl.IsValid()) { ok = m_device->DestroyBindGroupLayout(m_bgl).IsOk() && ok; m_bgl = {}; }
            if (m_sampler.IsValid()) { ok = m_device->DestroySampler(m_sampler).IsOk() && ok; m_sampler = {}; }
            if (m_whiteView.IsValid()) { ok = m_device->DestroyTextureView(m_whiteView).IsOk() && ok; m_whiteView = {}; }
            if (m_whiteTex.IsValid()) { ok = m_device->DestroyTexture(m_whiteTex).IsOk() && ok; m_whiteTex = {}; }
            if (m_colorView.IsValid()) { ok = m_device->DestroyTextureView(m_colorView).IsOk() && ok; m_colorView = {}; }
            if (m_colorTex.IsValid()) { ok = m_device->DestroyTexture(m_colorTex).IsOk() && ok; m_colorTex = {}; }
            ok = m_device->WaitIdle().IsOk() && ok;
            m_device->Poll();
        }
        m_cpuVerts.Reset();
        m_batchVertOffsets.Reset();
        m_vertBufCap = 0u;
        m_device = nullptr;
        m_initialized = false;
        return ok;
    }

    void Shutdown() noexcept {
        (void)ShutdownAndVerify();
    }

    void ConfigureGraphics(render::Graphics2D& g2d) const noexcept {
        g2d.SetDefaultPipelines(m_alphaPipeline, m_premulPipeline);
        g2d.SetDefaultSampler(m_sampler);
        g2d.SetWhiteTexture(m_whiteTex);
    }

    [[nodiscard]] rhi::TextureHandle ColorTexture() const noexcept { return m_colorTex; }

    [[nodiscard]] Result<void> RenderFrame(const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                           rhi::ColorF clearColor, FrameStats& outStats) noexcept {
        outStats = FrameStats{};
        if (!m_initialized || m_device == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, "DATA03.Gpu", "UiMeshGpuRenderer not initialized", 0u});
        }
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 4u;
        bcfg.uploadChunkBytes = 4u * 1024u * 1024u;
        Result<void> step = batcher.Compile(graphics, bcfg);
        if (step.IsErr()) {
            return step;
        }

        const float invHalfW = 2.0f / static_cast<float>(kWidth);
        const float invHalfH = 2.0f / static_cast<float>(kHeight);

        const Span<const render::Vertex2D> srcVerts = batcher.MergedVertices();
        const Span<const uint16_t> srcIdx16 = batcher.MergedIndices16();
        const Span<const uint32_t> srcIdx32 = batcher.MergedIndices32();
        const Span<const render::DrawBatch2D> batches = batcher.Batches();

        m_cpuVerts.Clear();
        m_batchVertOffsets.Clear();
        size_t totalVerts = 0u;
        for (size_t bi = 0u; bi < batches.Size(); ++bi) {
            if (batches[bi].kind == render::Draw2DKind::IndexedMesh20B) {
                if (batches[bi].elementCount > kMaxVertexCapacity - totalVerts) {
                    return Result<void>::Failure(
                        Error{ErrorCode::OutOfCapacity, "DATA03.Gpu", "vertex count overflow", 1u});
                }
                totalVerts += batches[bi].elementCount;
            }
        }
        if ((totalVerts > 0u && !m_cpuVerts.Reserve(totalVerts)) ||
            (batches.Size() > 0u && !m_batchVertOffsets.Reserve(batches.Size()))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, "DATA03.Gpu", "vertex stream reserve failed", 1u});
        }

        for (size_t bi = 0u; bi < batches.Size(); ++bi) {
            const render::DrawBatch2D& b = batches[bi];
            if (!m_batchVertOffsets.TryPushBack(static_cast<uint32_t>(m_cpuVerts.Size()))) {
                return Result<void>::Failure(
                    Error{ErrorCode::OutOfMemory, "DATA03.Gpu", "batch offset push failed", 1u});
            }
            if (b.kind == render::Draw2DKind::IndexedMesh20B) {
                const bool isU16 = (b.indexFormat == rhi::IndexFormat::Uint16);
                const size_t idxSize = isU16 ? srcIdx16.Size() : srcIdx32.Size();
                if (static_cast<size_t>(b.firstElement) > idxSize ||
                    static_cast<size_t>(b.elementCount) > idxSize - static_cast<size_t>(b.firstElement)) {
                    return Result<void>::Failure(
                        Error{ErrorCode::InvalidArgument, "DATA03.Gpu", "index slice out of bounds", 1u});
                }
                for (uint32_t k = 0u; k < b.elementCount; ++k) {
                    const uint32_t relIdx = isU16 ? static_cast<uint32_t>(srcIdx16[b.firstElement + k])
                                                  : srcIdx32[b.firstElement + k];
                    if (static_cast<size_t>(b.firstVertex) >= srcVerts.Size() ||
                        static_cast<size_t>(relIdx) >= srcVerts.Size() - static_cast<size_t>(b.firstVertex)) {
                        return Result<void>::Failure(
                            Error{ErrorCode::InvalidArgument, "DATA03.Gpu", "vertex index out of bounds", 1u});
                    }
                    const render::Vertex2D& v = srcVerts[b.firstVertex + relIdx];
                    GpuVertex2D g{};
                    g.x = v.x * invHalfW - 1.0f;
                    g.y = 1.0f - v.y * invHalfH;
                    g.u = v.u;
                    g.v = v.v;
                    g.r = static_cast<float>(render::UnpackColorR(v.colorRGBA)) / 255.0f;
                    g.g = static_cast<float>(render::UnpackColorG(v.colorRGBA)) / 255.0f;
                    g.b = static_cast<float>(render::UnpackColorB(v.colorRGBA)) / 255.0f;
                    g.a = static_cast<float>(render::UnpackColorA(v.colorRGBA)) / 255.0f;
                    if (!m_cpuVerts.TryPushBack(g)) {
                        return Result<void>::Failure(
                            Error{ErrorCode::OutOfMemory, "DATA03.Gpu", "vertex stream push failed", 1u});
                    }
                }
            }
        }

        if (!m_cpuVerts.IsEmpty()) {
            step = EnsureVertexBuffer(m_cpuVerts.Size());
            if (step.IsOk()) {
                step = m_device->WriteBuffer(
                    m_vertBuf, 0u,
                    Span<const uint8_t>(reinterpret_cast<const uint8_t*>(m_cpuVerts.Data()),
                                        m_cpuVerts.Size() * sizeof(GpuVertex2D)));
            }
        }

        struct TransientView {
            rhi::TextureHandle tex{};
            rhi::TextureViewHandle view{};
        };
        Array<rhi::BindGroupHandle> frameBgs(m_alloc);
        Array<TransientView> extViews(m_alloc);
        if (step.IsOk() && (!frameBgs.Reserve(batches.Size() > 0u ? batches.Size() : 1u) || !extViews.Reserve(8u))) {
            step = Result<void>::Failure(Error{ErrorCode::OutOfMemory, "DATA03.Gpu", "frame bg reserve failed", 2u});
        }

        auto resolveView = [&](rhi::TextureHandle tex) -> Result<rhi::TextureViewHandle> {
            if (!tex.IsValid() || tex == m_whiteTex) {
                return Result<rhi::TextureViewHandle>::Success(m_whiteView);
            }
            for (size_t i = 0u; i < extViews.Size(); ++i) {
                if (extViews.Data()[i].tex == tex) {
                    return Result<rhi::TextureViewHandle>::Success(extViews.Data()[i].view);
                }
            }
            rhi::TextureViewDesc tvd{};
            tvd.label = StringView("Data03.ExtUiTexView");
            Result<rhi::TextureViewHandle> created = m_device->CreateTextureView(tex, tvd);
            if (created.IsErr()) {
                return created.GetError();
            }
            if (!extViews.TryPushBack(TransientView{tex, created.Value()})) {
                (void)m_device->DestroyTextureView(created.Value());
                return Result<rhi::TextureViewHandle>::Failure(
                    Error{ErrorCode::OutOfMemory, "DATA03.Gpu", "ext view push failed", 3u});
            }
            return Result<rhi::TextureViewHandle>::Success(created.Value());
        };

        outStats.batchCount = static_cast<uint32_t>(batches.Size());
        outStats.meshVertices = static_cast<uint32_t>(m_cpuVerts.Size());

        if (step.IsOk()) {
            rhi::CommandEncoder enc;
            step = enc.Initialize(*m_device, m_alloc, {});
            if (step.IsOk()) {
                rhi::RenderPassColorAttachment colorAtt{};
                colorAtt.view = m_colorView;
                colorAtt.loadOp = rhi::LoadOp::Clear;
                colorAtt.storeOp = rhi::StoreOp::Store;
                colorAtt.clearValue = clearColor;

                rhi::RenderPassDesc rp{};
                rp.label = StringView("Data03.UiPass");
                rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
                step = enc.BeginRenderPass(rp);
                if (step.IsOk()) {
                    step = enc.SetViewport(rhi::ViewportRect{0.0f, 0.0f, static_cast<float>(kWidth),
                                                             static_cast<float>(kHeight), 0.0f, 1.0f});
                }

                const rhi::Rect2D fullScissor{0, 0, kWidth, kHeight};
                for (size_t bi = 0u; bi < batches.Size() && step.IsOk(); ++bi) {
                    const render::DrawBatch2D& b = batches[bi];
                    if (b.kind != render::Draw2DKind::IndexedMesh20B || b.elementCount == 0u) {
                        continue;
                    }
                    rhi::Rect2D scissor = fullScissor;
                    if (b.key.clipStateId != 0u) {
                        const render::ClipState2D* cs = graphics.TryGetClipState(b.key.clipStateId);
                        if (cs == nullptr || cs->empty || cs->rect.width == 0u || cs->rect.height == 0u) {
                            continue;
                        }
                        scissor = ClampScissor(cs->rect);
                        if (scissor.width == 0u || scissor.height == 0u) {
                            continue;
                        }
                    }
                    step = enc.SetScissor(scissor);
                    if (step.IsErr()) break;

                    const rhi::TextureHandle srcTex = b.textureSlotCount > 0u ? b.textureSlots[0] : rhi::TextureHandle{};
                    Result<rhi::TextureViewHandle> tv = resolveView(srcTex);
                    if (tv.IsErr()) {
                        step = tv.GetError();
                        break;
                    }
                    const rhi::BindGroupEntry entries[2] = {
                        {0u, rhi::BindGroupResource::FromTextureView(tv.Value())},
                        {1u, rhi::BindGroupResource::FromSampler(m_sampler)},
                    };
                    rhi::BindGroupHandle bg{};
                    step = TakeHandle(
                        m_device->CreateBindGroup(
                            {StringView("Data03.MeshBG"), m_bgl, Span<const rhi::BindGroupEntry>(entries, 2u)}),
                        bg);
                    if (step.IsOk()) {
                        if (!frameBgs.TryPushBack(bg)) {
                            (void)m_device->DestroyBindGroup(bg);
                            step = Result<void>::Failure(
                                Error{ErrorCode::OutOfMemory, "DATA03.Gpu", "frame bg push failed", 4u});
                        } else {
                            const bool premul =
                                (b.key.blendMode == static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha));
                            step = enc.SetPipeline(premul ? m_premulPipeline : m_alphaPipeline);
                        }
                    }
                    if (step.IsOk()) {
                        step = enc.SetBindGroup(0u, bg);
                    }
                    if (step.IsOk()) {
                        const uint32_t* batchOff = m_batchVertOffsets.TryGet(bi);
                        if (batchOff == nullptr) {
                            step = Result<void>::Failure(
                                Error{ErrorCode::InvalidState, "DATA03.Gpu", "missing batch vertex offset", 5u});
                        } else {
                            const uint64_t vOff = static_cast<uint64_t>(*batchOff) * sizeof(GpuVertex2D);
                            step = enc.SetVertexBuffer(0u, m_vertBuf, vOff);
                        }
                    }
                    if (step.IsOk()) {
                        step = enc.Draw(b.elementCount, 1u, 0u, 0u);
                        ++outStats.drawCalls;
                    }
                }

                if (step.IsOk()) {
                    step = enc.EndRenderPass();
                }
                if (step.IsOk()) {
                    Result<rhi::CommandBuffer> cmd = enc.Finish();
                    if (cmd.IsErr()) {
                        step = cmd.GetError();
                    } else {
                        Result<rhi::SubmissionToken> sub = m_device->Submit(cmd.Value());
                        if (sub.IsErr()) {
                            step = sub.GetError();
                        } else {
                            outStats.token = sub.Value();
                            step = m_device->WaitIdle();
                        }
                    }
                } else {
                    enc.Abort();
                }
            }
        }

        outStats.externalViews = static_cast<uint32_t>(extViews.Size());
        for (size_t i = 0u; i < frameBgs.Size(); ++i) {
            if (frameBgs.Data()[i].IsValid()) {
                const Result<void> d = m_device->DestroyBindGroup(frameBgs.Data()[i]);
                if (step.IsOk() && d.IsErr()) step = d;
            }
        }
        for (size_t i = 0u; i < extViews.Size(); ++i) {
            if (extViews.Data()[i].view.IsValid()) {
                const Result<void> d = m_device->DestroyTextureView(extViews.Data()[i].view);
                if (step.IsOk() && d.IsErr()) step = d;
            }
        }
        const Result<void> finalWait = m_device->WaitIdle();
        m_device->Poll();
        if (step.IsOk() && finalWait.IsErr()) {
            step = finalWait;
        }
        return step;
    }

private:
    static rhi::Rect2D ClampScissor(rhi::Rect2D rect) noexcept {
        int32_t x0 = rect.x < 0 ? 0 : rect.x;
        int32_t y0 = rect.y < 0 ? 0 : rect.y;
        int64_t x1 = static_cast<int64_t>(rect.x) + static_cast<int64_t>(rect.width);
        int64_t y1 = static_cast<int64_t>(rect.y) + static_cast<int64_t>(rect.height);
        if (x1 > static_cast<int64_t>(kWidth)) x1 = static_cast<int64_t>(kWidth);
        if (y1 > static_cast<int64_t>(kHeight)) y1 = static_cast<int64_t>(kHeight);
        if (x1 <= x0 || y1 <= y0) return rhi::Rect2D{0, 0, 0u, 0u};
        return rhi::Rect2D{x0, y0, static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)};
    }

    Result<void> UploadTextureRGBA8(rhi::TextureHandle texture, uint32_t w, uint32_t h,
                                    Span<const uint8_t> pixels) noexcept {
        if (!texture.IsValid() || w == 0u || h == 0u || w > (UINT32_MAX / 4u) ||
            pixels.Data() == nullptr ||
            static_cast<uint64_t>(w) * 4ull * static_cast<uint64_t>(h) != static_cast<uint64_t>(pixels.Size())) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, "DATA03.Gpu", "invalid texture upload dimensions", 6u});
        }
        rhi::BufferDesc bd{};
        bd.label = StringView("Data03.TexUpload");
        bd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        bd.size = pixels.Size();
        rhi::BufferHandle staging{};
        Result<void> step = TakeHandle(m_device->CreateBuffer(bd), staging);
        if (step.IsErr()) return step;
        step = m_device->WriteBuffer(staging, 0u, pixels);
        if (step.IsOk()) {
            rhi::CommandEncoder enc;
            step = enc.Initialize(*m_device, m_alloc, {});
            if (step.IsOk()) {
                rhi::BufferTextureCopy copy{};
                copy.buffer = staging;
                copy.bufferOffset = 0u;
                copy.bytesPerRow = w * 4u;
                copy.rowsPerImage = h;
                copy.texture = texture;
                copy.extent = rhi::Extent3D{w, h, 1u};
                step = enc.CopyBufferToTexture(copy);
            }
            if (step.IsOk()) {
                Result<rhi::CommandBuffer> cmd = enc.Finish();
                if (cmd.IsErr()) {
                    step = cmd.GetError();
                } else {
                    Result<rhi::SubmissionToken> sub = m_device->Submit(cmd.Value());
                    step = sub.IsErr() ? sub.GetError() : m_device->WaitIdle();
                }
            } else {
                enc.Abort();
            }
        }
        const Result<void> d = m_device->DestroyBuffer(staging);
        const Result<void> w2 = m_device->WaitIdle();
        if (step.IsErr()) return step;
        if (d.IsErr()) return d;
        return w2;
    }

    Result<void> EnsureVertexBuffer(size_t count) noexcept {
        if (count == 0u || count > kMaxVertexCapacity) {
            return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, "DATA03.Gpu", "vertex buffer capacity exceeded", 7u});
        }
        if (m_vertBuf.IsValid() && count <= m_vertBufCap) {
            return Result<void>::Success();
        }
        size_t nextCap = m_vertBufCap > 0u ? m_vertBufCap : 1024u;
        while (nextCap < count) {
            if (nextCap > (kMaxVertexCapacity / 2u)) {
                nextCap = kMaxVertexCapacity;
                break;
            }
            nextCap *= 2u;
        }
        if (m_vertBuf.IsValid()) {
            (void)m_device->WaitIdle();
            const Result<void> d = m_device->DestroyBuffer(m_vertBuf);
            m_vertBuf = {};
            m_vertBufCap = 0u;
            if (d.IsErr()) return d;
        }
        rhi::BufferDesc bd{};
        bd.label = StringView("Data03.MeshVerts");
        bd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        bd.size = static_cast<uint64_t>(nextCap) * sizeof(GpuVertex2D);
        Result<void> step = TakeHandle(m_device->CreateBuffer(bd), m_vertBuf);
        if (step.IsOk()) m_vertBufCap = nextCap;
        return step;
    }

    AllocatorContext m_alloc{};
    rhi::IDevice* m_device = nullptr;
    bool m_initialized = false;
    rhi::TextureHandle m_colorTex{};
    rhi::TextureViewHandle m_colorView{};
    rhi::TextureHandle m_whiteTex{};
    rhi::TextureViewHandle m_whiteView{};
    rhi::SamplerHandle m_sampler{};
    rhi::BindGroupLayoutHandle m_bgl{};
    rhi::PipelineLayoutHandle m_pipeLayout{};
    rhi::ShaderModuleHandle m_vs{};
    rhi::ShaderModuleHandle m_fs{};
    rhi::RenderPipelineHandle m_premulPipeline{};
    rhi::RenderPipelineHandle m_alphaPipeline{};
    rhi::BufferHandle m_vertBuf{};
    size_t m_vertBufCap = 0u;
    Array<GpuVertex2D> m_cpuVerts;
    Array<uint32_t> m_batchVertOffsets;
};

struct FrameCaptureMeta {
    const char* name = "";
    int32_t score = 0;
    int32_t gold = 0;
    int32_t clicks = 0;
    uint64_t leftUpdatePassCount = 0u;
    uint64_t leftLayoutCount = 0u;
    uint64_t leftLayoutVersion = 0u;
    uint64_t rightUpdatePassCount = 0u;
    uint64_t rightLayoutCount = 0u;
    uint64_t rightLayoutVersion = 0u;
    uint64_t generateStringCalls = 0u;
    uint32_t drawCalls = 0u;
    uint32_t meshVertices = 0u;
    uint32_t leftInkPixels = 0u;
    uint32_t rightInkPixels = 0u;
    ui::UiFixedText<64> domLeftMirror{};
    ui::UiFixedText<64> domLeftScore{};
    ui::UiFixedText<64> domRightGold{};
    ui::UiFixedText<64> domRightClicks{};
    ui::UiFixedText<64> domClaimBtn{};
    ui::UiRectI leftPanelRect{};
    ui::UiRectI leftScoreRect{};
    ui::UiRectI rightPanelRect{};
    ui::UiRectI rightGoldRect{};
    ui::UiRectI rightClicksRect{};
    ui::UiRectI claimBtnRect{};
    char rgbaSha256[65]{};
};

// Two spatially separated Chinese RmlUi 6.1 panels rendered into one 512x256 GPU ScreenCanvas:
//   * Left panel context (`left_ctx`, `hud_left`): bound ONLY to generated `score` (2001)
//   * Right panel context (`right_ctx`, `hud_right`): bound to generated `gold` (2002), `clicks` (2003), `ClaimGold(25)`
inline constexpr char kHudRcss[] =
    "body { font-family: \"Microsoft YaHei\"; font-size: 20px; width: 512px; height: 256px; margin: 0px; padding: 0px; "
    "background-color: transparent; color: #f8fafc; }\n"
    "#left_panel { display: block; position: absolute; left: 16px; top: 16px; width: 224px; height: 224px; "
    "background-color: #16233a; }\n"
    "#left_title { display: block; position: absolute; left: 16px; top: 16px; width: 192px; height: 32px; color: #e2e8f0; }\n"
    "#left_score { display: block; position: absolute; left: 16px; top: 68px; width: 192px; height: 40px; color: #fde047; }\n"
    "#left_hint { display: block; position: absolute; left: 16px; top: 128px; width: 192px; height: 32px; color: #94a3b8; }\n"
    "#right_panel { display: block; position: absolute; left: 272px; top: 16px; width: 224px; height: 224px; "
    "background-color: #1c243b; }\n"
    "#right_title { display: block; position: absolute; left: 16px; top: 16px; width: 192px; height: 32px; color: #e2e8f0; }\n"
    "#right_gold { display: block; position: absolute; left: 16px; top: 60px; width: 192px; height: 36px; color: #38bdf8; }\n"
    "#right_clicks { display: block; position: absolute; left: 16px; top: 104px; width: 192px; height: 32px; color: #4ade80; }\n"
    "#claim_btn { display: block; position: absolute; left: 16px; top: 152px; width: 168px; height: 48px; "
    "padding-left: 14px; padding-top: 10px; background-color: #2563eb; color: #ffffff; }\n";

inline constexpr char kLeftPanelRml[] =
    "<rml><head><title>DATA-03 Left</title><link type=\"text/rcss\" href=\"data03.rcss\"/></head>"
    "<body data-model=\"hud_left\">"
    "  <div id=\"left_panel\">"
    "    <div id=\"left_title\">\xE7\xA7\xAF\xE5\x88\x86\xE9\x9D\xA2\xE6\x9D\xBF</div>"
    "    <div id=\"left_score\">\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A{{ score }}</div>"
    "    <div id=\"left_hint\">\xE4\xBB\x85\xE7\xBB\x91\xE5\xAE\x9A\xE7\xA7\xAF\xE5\x88\x86{{ mirror }}</div>"
    "  </div>"
    "</body></rml>";

inline constexpr char kRightPanelRml[] =
    "<rml><head><title>DATA-03 Right</title><link type=\"text/rcss\" href=\"data03.rcss\"/></head>"
    "<body data-model=\"hud_right\">"
    "  <div id=\"right_panel\">"
    "    <div id=\"right_title\">\xE8\xB4\xA2\xE5\xAF\x8C\xE9\x9D\xA2\xE6\x9D\xBF</div>"
    "    <div id=\"right_gold\">\xE9\x87\x91\xE5\xB8\x81\xEF\xBC\x9A{{ gold }}</div>"
    "    <div id=\"right_clicks\">\xE7\x82\xB9\xE5\x87\xBB\xEF\xBC\x9A{{ clicks }}</div>"
    "    <button id=\"claim_btn\" data-event-click=\"ClaimGold(25)\">\xE9\xA2\x86\xE5\x8F\x96\xE9\x87\x91\xE5\xB8\x81</button>"
    "  </div>"
    "</body></rml>";

inline constexpr char kBadRmlMalformed[] =
    "<rml><head><style>#broken { width: ; invalid_decl_without_colon }</style></head>"
    "<body data-model=\"hud_right\"><div id=\"bad\">{{ nonexistent_mana }}</div></body></rml>";

template <class DeviceT>
inline bool RunData03GpuSuite(DeviceT& device,
                              Result<void> (*readbackFn)(DeviceT&, rhi::TextureHandle, Span<uint8_t>),
                              ui::IGlyphRasterizer* rasterizer,
                              const char* backendName,
                              const char* adapterName,
                              String& outReportJson) noexcept {
    namespace gen = ::nova::generated::das_bindings;
    const AllocatorContext alloc = gHeap.Context();
    uint32_t checks = 0u;
    uint32_t failures = 0u;

    auto check = [&](bool cond, const char* label) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            printf("FAIL [DATA03:%s] %s\n", backendName, label);
        }
    };

    if (readbackFn == nullptr || rasterizer == nullptr || backendName == nullptr || adapterName == nullptr) {
        return false;
    }
    memset(gFrames, 0, sizeof(gFrames));
    memset(gParityScratchFrame, 0, sizeof(gParityScratchFrame));

    const rhi::ColorF clearColor{12.0f / 255.0f, 19.0f / 255.0f, 34.0f / 255.0f, 1.0f};
    const uintptr_t stackBytes = emscripten_stack_get_base() - emscripten_stack_get_end();
    check(stackBytes == 65536u, "default WASM stack is 64 KiB");
    check(Sha256::SelfTest(), "zero-STL SHA-256 NIST FIPS 180-4 known-answer self-test");
    {
        const ui::UiRectI overflowRect{INT32_MAX, INT32_MAX, 100, 100};
        const ui::UiRectI negativeRect{10, 10, -5, 20};
        const ui::UiRectI outsideRect{static_cast<int32_t>(kWidth) + 32, 0, 64, 64};
        check(DiffSubRect(nullptr, gFrames[0], overflowRect).diffPixels == 0u &&
                  DiffSubRect(gFrames[0], gFrames[1], overflowRect).diffPixels == 0u &&
                  DiffSubRect(gFrames[0], gFrames[1], negativeRect).diffPixels == 0u &&
                  DiffSubRect(gFrames[0], gFrames[1], outsideRect).diffPixels == 0u &&
                  CountNonSolidPixels(gFrames[0], overflowRect, 0u, 0u, 0u) == 0u,
              "pixel diff/count helpers guard null, negative, and int32 overflow rects");
    }
    check(device.PollGlError() == 0u && !device.IsContextLost(), "pre-suite WebGL2 context clean");
    FrameCaptureMeta frames[kFrameCount]{};
    frames[0].name = "baseline";
    frames[1].name = "score_dirty";
    frames[2].name = "post_bad_bind";
    frames[3].name = "post_recovery_click";

    uint32_t rejectedProductionTables = 0u;
    uint64_t scoreNotificationCount = 0u;
    uint64_t idleLeftDeltaLayout = 0u;
    uint64_t idleRightDeltaLayout = 0u;
    uint64_t scoreLeftDeltaUpdatePass = 0u;
    uint64_t scoreLeftDeltaLayoutCount = 0u;
    uint64_t scoreLeftDeltaLayoutVersion = 0u;
    uint64_t scoreRightDeltaUpdatePass = 0u;
    uint64_t scoreRightDeltaLayoutCount = 0u;
    uint64_t scoreRightDeltaLayoutVersion = 0u;
    uint64_t scoreDeltaGenerateString = 0u;

    uint64_t clickLeftDeltaLayoutCount = 0u;
    uint64_t clickRightDeltaLayoutCount = 0u;

    SubRectDiff scoreLeftPanelDiff{};
    SubRectDiff scoreLeftTextDiff{};
    SubRectDiff scoreRightPanelDiff{};
    SubRectDiff scoreOutsideLeftDiff{};
    SubRectDiff badBindFullDiff{};
    SubRectDiff clickRightPanelDiff{};
    SubRectDiff clickRightGoldDiff{};
    SubRectDiff clickRightClicksDiff{};
    SubRectDiff clickLeftPanelDiff{};

    AutoBindErrorRecord errMissingField{};
    AutoBindErrorRecord errBadFieldId{};
    AutoBindErrorRecord errTypeConflictScore{};
    AutoBindErrorRecord errTypeConflictBonus{};
    AutoBindErrorRecord errMissingAction{};
    AutoBindErrorRecord errWriteTypeConflict{};
    AutoBindErrorRecord errWriteUnknownId{};
    ErrorCode directMissingCode = ErrorCode::Ok;
    ErrorCode directTypeConflictCode = ErrorCode::Ok;
    ErrorCode directDupRegCode = ErrorCode::Ok;
    ErrorCode badDocLoadCode = ErrorCode::Ok;

    uint32_t rejectedBadBindings = 0u;
    uint32_t drainedOnFirstClick = 0u;
    uint32_t finalClicks = 0u;
    int32_t finalScore = 0;
    int32_t finalGold = 0;
    uint32_t claimActionRegCount = 0u;
    uint32_t rasterizerBackendKind = rasterizer != nullptr ? static_cast<uint32_t>(rasterizer->BackendKind()) : 0u;
    uint64_t glyphsRasterized = 0u;

    {
        UiMeshGpuRenderer gpuRenderer;
        render::CanvasComposer composer;
        render::Graphics2D graphics;
        render::Batcher2D batcher;
        ui::UiSystem ui;
        GeneratedUiAutoBinder binder;

        {
            UiMeshGpuRenderer::FrameStats dummyStats{};
            check(gpuRenderer.Initialize(alloc, nullptr).Code() == ErrorCode::InvalidArgument,
                  "gpuRenderer rejects null device");
            check(gpuRenderer.RenderFrame(graphics, batcher, clearColor, dummyStats).Code() == ErrorCode::InvalidState,
                  "gpuRenderer rejects RenderFrame before Initialize");
        }
        check(CheckResult(gpuRenderer.Initialize(alloc, &device), "UiMeshGpuRenderer::Initialize"), "gpuRenderer init");
        check(CheckResult(composer.RegisterScreenCanvas(2u, 1u, render::kScreenCanvasDefaultOrder), "RegisterScreenCanvas"),
              "screen canvas");
        check(CheckResult(graphics.Initialize(alloc, 256u, 512u, 2048u), "Graphics2D::Initialize"), "g2d init");
        check(CheckResult(batcher.Initialize(alloc, 256u, 512u, 2048u), "Batcher2D::Initialize"), "batcher init");

        ui::UiSystemConfig uiCfg{};
        uiCfg.allocator = alloc;
        uiCfg.device = &device;
        uiCfg.graphics2D = &graphics;
        uiCfg.rasterizer = rasterizer;
        uiCfg.atlasConfig.pageWidth = 256u;
        uiCfg.atlasConfig.pageHeight = 256u;
        uiCfg.atlasConfig.maxPages = 2u;
        uiCfg.atlasConfig.paddingPx = 1u;
        uiCfg.uiCanvasId = 2u;
        uiCfg.uiCanvasOrder = render::kScreenCanvasDefaultOrder;
        uiCfg.uiViewportId = 1u;
        uiCfg.meshSubmitMode = ui::UiMeshSubmitMode::CpuTransformed;

        check(CheckResult(ui.Initialize(uiCfg), "UiSystem::Initialize"), "ui init");
        check(CheckResult(ui.SetMemoryFile(StringView("data03.rcss"), StringView(kHudRcss)), "SetMemoryFile.rcss"),
              "rcss memory file");

        Result<ui::UiContextHandle> leftCtxRes =
            ui.CreateContext(StringView("data03_left"), static_cast<int32_t>(kWidth), static_cast<int32_t>(kHeight), 1.0f);
        Result<ui::UiContextHandle> rightCtxRes =
            ui.CreateContext(StringView("data03_right"), static_cast<int32_t>(kWidth), static_cast<int32_t>(kHeight), 1.0f);
        check(leftCtxRes.IsOk() && rightCtxRes.IsOk(), "CreateContext left & right");
        const ui::UiContextHandle leftCtx = leftCtxRes.IsOk() ? leftCtxRes.Value() : ui::UiContextHandle{};
        ui::UiContextHandle rightCtx = rightCtxRes.IsOk() ? rightCtxRes.Value() : ui::UiContextHandle{};

        AutoBindState state{};
        state.score = 1789;
        state.gold = 50;
        state.clicks = 0;
        state.statusLabel.Assign(StringView("READY"));
        state.bonusActive = false;

        check(binder.ReadGeneratedTable(), "generated property table and action signature");
        check(ui.SetDispatchContext(leftCtx, 1u, 1u, 100u).IsOk() &&
                  ui.SetDispatchContext(rightCtx, 1u, 1u, 100u).IsOk(), "SetDispatchContext");

        const PanelBindingSpec kValidPanels[] = {
            {"left_panel", "score", gen::HudBindStateFieldIds::kScore, AutoBindFieldKind::Int32},
            {"right_panel", "gold", gen::HudBindStateFieldIds::kGold, AutoBindFieldKind::Int32},
            {"right_panel", "clicks", gen::HudBindStateFieldIds::kClicks, AutoBindFieldKind::Int32},
        };
        for (size_t i = 0u; i < sizeof(kValidPanels) / sizeof(kValidPanels[0]); ++i) {
            check(binder.ValidatePanelBindingSpec(kValidPanels[i]).IsOk(), "valid panel spec");
        }
        check(binder.ValidateActionBindingSpec({"claim_btn", "ClaimGold", kActionIdClaimGold}).IsOk(),
              "valid action spec");

        Result<ui::UiDocumentHandle> leftDocRes =
            binder.MountLeft(ui, leftCtx, kLeftPanelRml);
        Result<ui::UiDocumentHandle> rightDocRes =
            binder.MountRight(ui, rightCtx, kRightPanelRml, "data03_right.rml");
        check(leftDocRes.IsOk() && rightDocRes.IsOk(), "LoadBoundDocument left & right");
        const ui::UiDocumentHandle leftDoc = leftDocRes.IsOk() ? leftDocRes.Value() : ui::UiDocumentHandle{};
        ui::UiDocumentHandle rightDoc = rightDocRes.IsOk() ? rightDocRes.Value() : ui::UiDocumentHandle{};

        auto renderAndCapture = [&](uint32_t frameIdx, const AutoBindState& curState) -> bool {
            if (frameIdx >= kFrameCount) {
                return false;
            }
            graphics.BeginFrame();
            gpuRenderer.ConfigureGraphics(graphics);
            if (!CheckResult(composer.ActivateCanvas(graphics, 2u), "ActivateCanvas")) return false;
            ui.BeginFrame();
            if (!CheckResult(ui.UpdateContext(leftCtx, 0.0), "UpdateContext.left")) return false;
            if (!CheckResult(ui.UpdateContext(rightCtx, 0.0), "UpdateContext.right")) return false;
            if (!CheckResult(ui.RenderContext(leftCtx, &graphics), "RenderContext.left")) return false;
            if (!CheckResult(ui.RenderContext(rightCtx, &graphics), "RenderContext.right")) return false;

            UiMeshGpuRenderer::FrameStats rStats{};
            if (!CheckResult(gpuRenderer.RenderFrame(graphics, batcher, clearColor, rStats), "RenderFrame")) {
                return false;
            }
            ui.NotifyFrameSubmitted(rStats.token);
            (void)ui.CollectDeferredDeletions(rStats.token);

            memset(gFrames[frameIdx], 0, kImageBytes);
            if (!CheckResult(readbackFn(device, gpuRenderer.ColorTexture(), Span<uint8_t>(gFrames[frameIdx], kImageBytes)),
                             "GPU Readback")) {
                return false;
            }
            if (device.PollGlError() != 0u || device.IsContextLost()) {
                printf("FAIL [DATA03:%s] WebGL2 error or context lost after frame %u\n",
                       backendName, static_cast<unsigned>(frameIdx));
                return false;
            }

            ui::UiDomSnapshot leftDom{};
            ui::UiDomSnapshot rightDom{};
            if (!CheckResult(ui.CaptureDomSnapshot(leftCtx, leftDoc, alloc, leftDom), "CaptureDomSnapshot.left")) {
                return false;
            }
            if (!CheckResult(ui.CaptureDomSnapshot(rightCtx, rightDoc, alloc, rightDom), "CaptureDomSnapshot.right")) {
                return false;
            }
            const ui::UiContextStats lStats = ui.GetContextStats(leftCtx);
            const ui::UiContextStats rCtxStats = ui.GetContextStats(rightCtx);
            FrameCaptureMeta& m = frames[frameIdx];
            m.score = curState.score;
            m.gold = curState.gold;
            m.clicks = curState.clicks;
            m.leftUpdatePassCount = lStats.updatePassCount;
            m.leftLayoutCount = lStats.layoutCount;
            m.leftLayoutVersion = lStats.layoutVersion;
            m.rightUpdatePassCount = rCtxStats.updatePassCount;
            m.rightLayoutCount = rCtxStats.layoutCount;
            m.rightLayoutVersion = rCtxStats.layoutVersion;
            m.generateStringCalls = lStats.generateStringCalls;
            m.drawCalls = rStats.drawCalls;
            m.meshVertices = rStats.meshVertices;
            if (const ui::UiDomNodeSnapshot* n = leftDom.FindById("left_panel")) m.leftPanelRect = n->hitRect;
            if (const ui::UiDomNodeSnapshot* n = leftDom.FindById("left_hint")) {
                m.domLeftMirror.Assign(n->text.View());
            }
            if (const ui::UiDomNodeSnapshot* n = leftDom.FindById("left_score")) {
                m.leftScoreRect = n->hitRect;
                m.domLeftScore.Assign(n->text.View());
            }
            if (const ui::UiDomNodeSnapshot* n = rightDom.FindById("right_panel")) m.rightPanelRect = n->hitRect;
            if (const ui::UiDomNodeSnapshot* n = rightDom.FindById("right_gold")) {
                m.rightGoldRect = n->hitRect;
                m.domRightGold.Assign(n->text.View());
            }
            if (const ui::UiDomNodeSnapshot* n = rightDom.FindById("right_clicks")) {
                m.rightClicksRect = n->hitRect;
                m.domRightClicks.Assign(n->text.View());
            }
            if (const ui::UiDomNodeSnapshot* n = rightDom.FindById("claim_btn")) {
                m.claimBtnRect = n->hitRect;
                m.domClaimBtn.Assign(n->text.View());
            }
            m.leftInkPixels = CountNonSolidPixels(gFrames[frameIdx], m.leftPanelRect, 0x16u, 0x23u, 0x3Au);
            m.rightInkPixels = CountNonSolidPixels(gFrames[frameIdx], m.rightPanelRect, 0x1Cu, 0x24u, 0x3Bu);
            Sha256::DigestHex(Span<const uint8_t>(gFrames[frameIdx], kImageBytes), m.rgbaSha256);
            return rStats.batchCount > 0u && rStats.drawCalls > 0u && rStats.meshVertices > 0u &&
                   rStats.externalViews > 0u &&
                   IsRectInsideViewport(m.leftPanelRect) && IsRectInsideViewport(m.leftScoreRect) &&
                   IsRectInsideViewport(m.rightPanelRect) && IsRectInsideViewport(m.rightGoldRect) &&
                   IsRectInsideViewport(m.rightClicksRect) && IsRectInsideViewport(m.claimBtnRect);
        };

        // ---- Capture 0: Baseline (score=1789, gold=50, clicks=0) ----
        check(renderAndCapture(0u, state), "capture 0 baseline");
        check(frames[0].domLeftScore.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "1789")), "f0 left_score DOM");
        check(frames[0].domRightGold.Equals(StringView("\xE9\x87\x91\xE5\xB8\x81\xEF\xBC\x9A" "50")), "f0 right_gold DOM");
        check(frames[0].domRightClicks.Equals(StringView("\xE7\x82\xB9\xE5\x87\xBB\xEF\xBC\x9A" "0")), "f0 right_clicks DOM");
        check(frames[0].domClaimBtn.Equals(StringView("\xE9\xA2\x86\xE5\x8F\x96\xE9\x87\x91\xE5\xB8\x81")), "f0 claim_btn DOM");
        check(frames[0].leftPanelRect.x + frames[0].leftPanelRect.width < frames[0].rightPanelRect.x,
              "panels spatially disjoint");
        check(frames[0].leftInkPixels > 100u && frames[0].rightInkPixels > 100u, "visible CJK ink in both panels");

        // Verify clean idle UpdateContext does ZERO layout passes on BOTH panels when no field changed.
        {
            const ui::UiContextStats l0 = ui.GetContextStats(leftCtx);
            const ui::UiContextStats r0 = ui.GetContextStats(rightCtx);
            using Fields = gen::HudBindStateFieldIds;
            check(ui.SetBoundInt32(leftDoc, Fields::kScore, 42).IsOk() &&
                  ui.SetBoundInt32(leftDoc, Fields::kScore, state.score).IsOk(), "score A-B-A");
            check(ui.SetBoundText(rightDoc, Fields::kStatusLabel, state.statusLabel.View()).IsOk() &&
                  ui.SetBoundText(rightDoc, Fields::kStatusLabel, "READY!").IsOk() &&
                  ui.SetBoundText(rightDoc, Fields::kStatusLabel, "READY").IsOk(), "text A-B-A");
            check(ui.SetBoundBool(rightDoc, Fields::kBonusActive, true).IsOk() &&
                  ui.SetBoundBool(rightDoc, Fields::kBonusActive, state.bonusActive).IsOk(), "bool A-B-A");
            check(ui.UpdateContext(leftCtx, 0.0).IsOk() && ui.UpdateContext(rightCtx, 0.0).IsOk(), "idle UpdateContext");
            check(ui.GetContextStats(leftCtx).dirtyNotifications == l0.dirtyNotifications &&
                  ui.GetContextStats(rightCtx).dirtyNotifications == r0.dirtyNotifications, "A-B-A no dirty variables");
            scoreNotificationCount = l0.dirtyNotifications;
            idleLeftDeltaLayout = ui.GetContextStats(leftCtx).layoutCount - l0.layoutCount;
            idleRightDeltaLayout = ui.GetContextStats(rightCtx).layoutCount - r0.layoutCount;
            check(idleLeftDeltaLayout == 0u && idleRightDeltaLayout == 0u, "idle no-op layout on both panels");
        }

        // ---- Capture 1: Mutate ONLY `score` (2001: 1789 -> 5907), DO NOT touch `gold` or `clicks` ----
        state.score = 5907;
        check(ui.SetBoundInt32(leftDoc, gen::HudBindStateFieldIds::kScore, state.score).IsOk(),
              "set score by stableFieldId");
        check(ui.SetBoundInt32(leftDoc, gen::HudBindStateFieldIds::kScore, state.score).IsOk(), "duplicate score");
        check(renderAndCapture(1u, state), "capture 1 score_dirty");
        scoreNotificationCount = ui.GetContextStats(leftCtx).dirtyNotifications - scoreNotificationCount;
        check(scoreNotificationCount == 2u, "two subscribed variables dirtied once each");
        check(frames[0].domLeftMirror.Equals("仅绑定积分1789") && frames[1].domLeftMirror.Equals("仅绑定积分5907"),
              "second score subscriber follows first");

        scoreLeftDeltaUpdatePass = frames[1].leftUpdatePassCount - frames[0].leftUpdatePassCount;
        scoreLeftDeltaLayoutCount = frames[1].leftLayoutCount - frames[0].leftLayoutCount;
        scoreLeftDeltaLayoutVersion = frames[1].leftLayoutVersion - frames[0].leftLayoutVersion;
        scoreRightDeltaUpdatePass = frames[1].rightUpdatePassCount - frames[0].rightUpdatePassCount;
        scoreRightDeltaLayoutCount = frames[1].rightLayoutCount - frames[0].rightLayoutCount;
        scoreRightDeltaLayoutVersion = frames[1].rightLayoutVersion - frames[0].rightLayoutVersion;
        scoreDeltaGenerateString = frames[1].generateStringCalls - frames[0].generateStringCalls;

        scoreLeftPanelDiff = DiffSubRect(gFrames[0], gFrames[1], frames[1].leftPanelRect);
        scoreLeftTextDiff = DiffSubRect(gFrames[0], gFrames[1], frames[1].leftScoreRect);
        scoreRightPanelDiff = DiffSubRect(gFrames[0], gFrames[1], frames[1].rightPanelRect);
        scoreOutsideLeftDiff = DiffOutsideRect(gFrames[0], gFrames[1], frames[1].leftPanelRect);

        // DOM assertions
        check(frames[1].domLeftScore.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "5907")), "f1 left_score updated");
        check(frames[1].domRightGold.Equals(StringView("\xE9\x87\x91\xE5\xB8\x81\xEF\xBC\x9A" "50")), "f1 right_gold untouched");
        check(frames[1].domRightClicks.Equals(StringView("\xE7\x82\xB9\xE5\x87\xBB\xEF\xBC\x9A" "0")), "f1 right_clicks untouched");
        // Strictly localized dirty layout refresh assertions: ONLY left panel refreshed (1), right panel untouched (0)!
        check(scoreLeftDeltaUpdatePass == 1u && scoreLeftDeltaLayoutCount == 1u && scoreLeftDeltaLayoutVersion == 1u,
              "left panel triggered exactly 1 dirty layout refresh");
        check(scoreRightDeltaUpdatePass == 0u && scoreRightDeltaLayoutCount == 0u && scoreRightDeltaLayoutVersion == 0u,
              "right panel triggered 0 layout refreshes");
        check(scoreDeltaGenerateString > 0u && scoreDeltaGenerateString <= 3u,
              "only left panel text nodes regenerated (right panel 4 text nodes untouched)");
        // GPU pixel readback sub-rect assertions
        check(scoreLeftPanelDiff.diffPixels > 0u && scoreLeftTextDiff.diffPixels > 0u,
              "left panel GPU pixels changed");
        check(scoreRightPanelDiff.diffPixels == 0u && scoreRightPanelDiff.maxChannelDiff == 0u,
              "right panel GPU pixels 0 diff");
        check(scoreOutsideLeftDiff.diffPixels == 0u && scoreOutsideLeftDiff.maxChannelDiff == 0u,
              "outside left panel GPU pixels 0 diff");

        const auto candidate = ui.CreateContext("candidate_right", static_cast<int32_t>(kWidth),
                                                 static_cast<int32_t>(kHeight), 1.0f);
        const ui::UiContextHandle candidateCtx = candidate.IsOk() ? candidate.Value() : ui::UiContextHandle{};
        check(candidate.IsOk() && ui.SetDispatchContext(candidateCtx, 2u, 1u, 101u).IsOk(), "new dispatch context");
        rejectedProductionTables = binder.RejectIncompatibleTables(ui, candidateCtx, kRightPanelRml);
        check(rejectedProductionTables == 8u, "invalid signatures and conflicting subscriptions rejected");

        // ---- Capture 2: Negative Control (Bad bindings rejected with structured errors, 0 pollution) ----
        {
            const Result<void> r1 = binder.ValidatePanelBindingSpec(
                {"bad_panel", "nonexistent_mana", 9999u, AutoBindFieldKind::Int32}, &errMissingField);
            check(r1.IsErr() && r1.Code() == ErrorCode::NotFound, "reject nonexistent field binding");

            const Result<void> r2 = binder.ValidatePanelBindingSpec(
                {"bad_panel", "score", 9998u, AutoBindFieldKind::Int32}, &errBadFieldId);
            check(r2.IsErr() && r2.Code() == ErrorCode::VersionMismatch, "reject mismatched stableFieldId");

            const Result<void> r3 = binder.ValidatePanelBindingSpec(
                {"bad_panel", "score", gen::HudBindStateFieldIds::kScore, AutoBindFieldKind::Bool},
                &errTypeConflictScore);
            check(r3.IsErr() && r3.Code() == ErrorCode::InvalidArgument, "reject score type conflict");

            const Result<void> r4 = binder.ValidatePanelBindingSpec(
                {"bad_panel", "bonus_active", gen::HudBindStateFieldIds::kBonusActive, AutoBindFieldKind::Int32},
                &errTypeConflictBonus);
            check(r4.IsErr() && r4.Code() == ErrorCode::InvalidArgument, "reject bonus_active type conflict");

            const Result<void> r5 = binder.ValidateActionBindingSpec(
                {"bad_btn", "GhostClick", 9999u}, &errMissingAction);
            check(r5.IsErr() && r5.Code() == ErrorCode::NotFound, "reject nonexistent action binding");

            const Result<void> r6 = binder.CheckWrite(
                ui.SetBoundBool(leftDoc, gen::HudBindStateFieldIds::kScore, true),
                gen::HudBindStateFieldIds::kScore, errWriteTypeConflict);
            check(r6.IsErr() && r6.Code() == ErrorCode::InvalidArgument, "reject typed write conflict");

            const Result<void> r7 = binder.CheckWrite(
                ui.SetBoundInt32(leftDoc, 9999u, 777), 9999u, errWriteUnknownId);
            check(r7.IsErr() && r7.Code() == ErrorCode::NotFound, "reject unknown stableFieldId write");

            const Result<void> d1 = ui.SetFieldInt32(rightCtx, StringView("hud_right"), StringView("missing_field"), 777);
            directMissingCode = d1.Code();
            check(d1.IsErr() && d1.Code() == ErrorCode::NotFound, "direct UiSystem reject missing field");

            const Result<void> d2 = ui.SetFieldBool(leftCtx, StringView("hud_left"), StringView("score"), true);
            directTypeConflictCode = d2.Code();
            check(d2.IsErr() && d2.Code() == ErrorCode::InvalidArgument, "direct UiSystem reject type conflict");

            const Result<void> d3 = ui.RegisterFieldInt32(leftCtx, StringView("hud_left"), StringView("score"), 0);
            directDupRegCode = d3.Code();
            check(d3.IsErr() && d3.Code() == ErrorCode::AlreadyExists, "direct UiSystem reject duplicate field");

            const Result<ui::UiDocumentHandle> badDoc =
                ui.LoadDocumentFromMemory(rightCtx, StringView(kBadRmlMalformed), StringView("bad_binding.rml"));
            badDocLoadCode = badDoc.Code();
            check(badDoc.IsErr() && badDoc.Code() == ErrorCode::CompileFailed, "reject malformed RML doc");
        }
        rejectedBadBindings = binder.RejectedBadBindings();
        check(rejectedBadBindings == 7u, "expected 7 binder rejections");

        // Re-render live valid documents and prove ZERO pollution in DOM, queue, layout counts, and GPU pixels!
        check(renderAndCapture(2u, state), "capture 2 post_bad_bind");
        const ui::UiRectI fullRect{0, 0, static_cast<int32_t>(kWidth), static_cast<int32_t>(kHeight)};
        badBindFullDiff = DiffSubRect(gFrames[1], gFrames[2], fullRect);
        check(badBindFullDiff.diffPixels == 0u && badBindFullDiff.maxChannelDiff == 0u,
              "bad binding left GPU render 100% unpolluted");
        check(frames[2].leftLayoutCount == frames[1].leftLayoutCount &&
                  frames[2].rightLayoutCount == frames[1].rightLayoutCount,
              "bad binding triggered 0 spurious layouts");
        check(frames[2].domLeftScore.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "5907")), "f2 score preserved");
        check(frames[2].domRightGold.Equals(StringView("\xE9\x87\x91\xE5\xB8\x81\xEF\xBC\x9A" "50")), "f2 gold preserved");
        check(frames[2].domRightClicks.Equals(StringView("\xE7\x82\xB9\xE5\x87\xBB\xEF\xBC\x9A" "0")), "f2 clicks preserved");
        check(ui.PendingActionEvents(leftCtx).Size() == 0u && ui.PendingActionEvents(rightCtx).Size() == 0u,
              "zero spurious action events");

        // ---- Capture 3: Recover valid binding + First click executes EXACTLY ONCE (clicks == 1) ----
        for (size_t i = 0u; i < sizeof(kValidPanels) / sizeof(kValidPanels[0]); ++i) {
            check(binder.ValidatePanelBindingSpec(kValidPanels[i]).IsOk(), "recovered panel spec valid");
        }
        check(binder.ValidateActionBindingSpec({"claim_btn", "ClaimGold", kActionIdClaimGold}).IsOk(),
              "recovered action spec valid");
        const auto recovery = binder.MountRight(ui, candidateCtx, kRightPanelRml, "data03_right_recovered.rml");
        check(recovery.IsOk(), "reload clean valid right document");
        if (recovery.IsOk() && ui.UpdateContext(candidateCtx, 0.0).IsOk()) {
            const ui::UiDocumentHandle retired = rightDoc;
            const ui::UiContextHandle oldCtx = rightCtx;
            rightDoc = recovery.Value();
            rightCtx = candidateCtx;
            check(ui.CloseDocument(oldCtx, retired).IsOk(), "retire previous right document");
            check(ui.SetBoundInt32(retired, gen::HudBindStateFieldIds::kGold, 99).IsErr(),
                  "retired document rejects old-world write before context destruction");
            check(ui.DestroyContext(oldCtx).IsOk(), "retire previous context");
            check(ui.SetBoundInt32(retired, gen::HudBindStateFieldIds::kGold, 99).IsErr(),
                  "destroyed context rejects old-world write");
        } else {
            check(false, "layout recovered right document");
        }
        check(ui.IsInputEnabled(rightCtx), "input enabled after recovery layout");

        const uint64_t leftLayoutBeforeClick = ui.GetContextStats(leftCtx).layoutCount;
        const uint64_t rightLayoutBeforeClick = ui.GetContextStats(rightCtx).layoutCount;

        ui::UiDomSnapshot recDom{};
        check(ui.CaptureDomSnapshot(rightCtx, rightDoc, alloc, recDom).IsOk(), "capture recovered right DOM");
        const ui::UiDomNodeSnapshot* recBtn = recDom.FindById(StringView("claim_btn"));
        check(recBtn != nullptr && recBtn->clickable && !recBtn->hitRect.IsEmpty(), "recovered claim_btn clickable");

        // Inject ONE single pointer click at the center of #claim_btn on a fresh simulation tick.
        check(ui.BeginStep(rightCtx, 2u).IsOk(), "BeginStep tick=2");
        if (recBtn != nullptr) {
            const Result<bool> clickRes =
                ui.ProcessPointerClick(rightCtx, recBtn->hitRect.CenterX(), recBtn->hitRect.CenterY(), 101u);
            check(clickRes.IsOk() && clickRes.Value(), "ProcessPointerClick hit claim_btn");
        }

        ui::UiActionEvent drainedEvents[8]{};
        const size_t drained = ui.DrainActionEvents(rightCtx, Span<ui::UiActionEvent>(drainedEvents, 8u));
        drainedOnFirstClick = static_cast<uint32_t>(drained);
        check(drained == 1u, "first click emitted exactly 1 action event");
        claimActionRegCount = gen::kTypes[0].method_count;
        check(claimActionRegCount == 1u && ui.GetContextStats(rightCtx).duplicateActionEventsDropped == 0u,
              "one action declaration and no duplicate callback delivery");
        check(ui.PendingActionEvents(rightCtx).Size() == 0u, "action queue empty after drain");

        for (size_t i = 0u; i < drained; ++i) {
            const ui::UiActionEvent& ev = drainedEvents[i];
            check(ev.worldKey == 2u && ev.entityRef == 101u && ev.targetTick == 2u,
                  "recovery first click targets the new world and entity");
            check(ev.actionId == kActionIdClaimGold, "actionId == ClaimGold");
            check(ev.actionName.Equals(StringView("ClaimGold")), "actionName == ClaimGold");
            check(ev.sourceElementId.Equals(StringView("claim_btn")), "sourceElementId == claim_btn");
            check(ev.arg.type == ui::UiActionArgType::Int64 && ev.arg.intValue == 25, "arg == 25");
            if (ev.actionId == kActionIdClaimGold) {
                state.clicks += 1;
                state.gold += static_cast<int32_t>(ev.arg.intValue);
            }
        }
        check(state.clicks == 1 && state.gold == 75 && state.score == 5907, "first click state clicks==1 gold==75");

        // Update ONLY right-panel fields (gold, clicks) by their generated stableFieldIds.
        check(ui.SetBoundInt32(rightDoc, gen::HudBindStateFieldIds::kGold, state.gold).IsOk(),
              "set gold by stableFieldId");
        check(ui.SetBoundInt32(rightDoc, gen::HudBindStateFieldIds::kClicks, state.clicks).IsOk(),
              "set clicks by stableFieldId");

        check(renderAndCapture(3u, state), "capture 3 post_recovery_click");
        finalClicks = static_cast<uint32_t>(state.clicks);
        finalScore = state.score;
        finalGold = state.gold;

        clickLeftDeltaLayoutCount = frames[3].leftLayoutCount - leftLayoutBeforeClick;
        clickRightDeltaLayoutCount = frames[3].rightLayoutCount - rightLayoutBeforeClick;
        check(clickLeftDeltaLayoutCount == 0u && clickRightDeltaLayoutCount == 1u,
              "click refreshed ONLY right panel layout (left=0, right=1)");

        clickRightPanelDiff = DiffSubRect(gFrames[2], gFrames[3], frames[3].rightPanelRect);
        clickRightGoldDiff = DiffSubRect(gFrames[2], gFrames[3], frames[3].rightGoldRect);
        clickRightClicksDiff = DiffSubRect(gFrames[2], gFrames[3], frames[3].rightClicksRect);
        clickLeftPanelDiff = DiffSubRect(gFrames[2], gFrames[3], frames[3].leftPanelRect);

        check(frames[3].domLeftScore.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "5907")), "f3 left_score untouched");
        check(frames[3].domRightGold.Equals(StringView("\xE9\x87\x91\xE5\xB8\x81\xEF\xBC\x9A" "75")), "f3 right_gold updated");
        check(frames[3].domRightClicks.Equals(StringView("\xE7\x82\xB9\xE5\x87\xBB\xEF\xBC\x9A" "1")), "f3 right_clicks updated");
        check(clickRightPanelDiff.diffPixels > 0u && clickRightGoldDiff.diffPixels > 0u &&
                  clickRightClicksDiff.diffPixels > 0u,
              "right panel GPU pixels updated on click");
        check(clickLeftPanelDiff.diffPixels == 0u && clickLeftPanelDiff.maxChannelDiff == 0u,
              "left panel GPU pixels 0 diff on right click");

        if (const ui::DynamicGlyphAtlas* atlas = ui.GetAtlas()) {
            glyphsRasterized = atlas->Stats().glyphsRasterized;
        }
        check(glyphsRasterized > 0u, "glyphs rasterized > 0");

        // Deterministic live WebGL2 GPU repeat parity check: re-render identical Frame 3 state into
        // scratch storage and verify 0 layout delta, 0 pixel diff, identical SHA-256, and 0 GL errors.
        {
            const uint64_t lLayoutPre = ui.GetContextStats(leftCtx).layoutCount;
            const uint64_t rLayoutPre = ui.GetContextStats(rightCtx).layoutCount;
            graphics.BeginFrame();
            gpuRenderer.ConfigureGraphics(graphics);
            bool repeatOk = CheckResult(composer.ActivateCanvas(graphics, 2u), "Repeat.ActivateCanvas");
            ui.BeginFrame();
            repeatOk = repeatOk && CheckResult(ui.UpdateContext(leftCtx, 0.0), "Repeat.UpdateContext.left") &&
                       CheckResult(ui.UpdateContext(rightCtx, 0.0), "Repeat.UpdateContext.right") &&
                       CheckResult(ui.RenderContext(leftCtx, &graphics), "Repeat.RenderContext.left") &&
                       CheckResult(ui.RenderContext(rightCtx, &graphics), "Repeat.RenderContext.right");
            UiMeshGpuRenderer::FrameStats repStats{};
            repeatOk = repeatOk &&
                       CheckResult(gpuRenderer.RenderFrame(graphics, batcher, clearColor, repStats), "Repeat.RenderFrame");
            if (repeatOk) {
                ui.NotifyFrameSubmitted(repStats.token);
                (void)ui.CollectDeferredDeletions(repStats.token);
                memset(gParityScratchFrame, 0, kImageBytes);
                repeatOk = CheckResult(
                    readbackFn(device, gpuRenderer.ColorTexture(), Span<uint8_t>(gParityScratchFrame, kImageBytes)),
                    "Repeat.Readback");
            }
            const ui::UiRectI fullViewport{0, 0, static_cast<int32_t>(kWidth), static_cast<int32_t>(kHeight)};
            const SubRectDiff repeatDiff = DiffSubRect(gFrames[3], gParityScratchFrame, fullViewport);
            char repeatSha[65]{};
            Sha256::DigestHex(Span<const uint8_t>(gParityScratchFrame, kImageBytes), repeatSha);
            check(repeatOk && repStats.drawCalls == frames[3].drawCalls && repStats.meshVertices == frames[3].meshVertices,
                  "repeat GPU render draw/vertex counts deterministic");
            check(ui.GetContextStats(leftCtx).layoutCount == lLayoutPre &&
                      ui.GetContextStats(rightCtx).layoutCount == rLayoutPre,
                  "repeat idle GPU render triggers 0 layout passes");
            check(repeatDiff.diffPixels == 0u && repeatDiff.maxChannelDiff == 0u &&
                      strcmp(repeatSha, frames[3].rgbaSha256) == 0,
                  "repeat live WebGL2 GPU readback 0-pixel-diff & identical SHA-256");
            check(device.PollGlError() == 0u && !device.IsContextLost(), "repeat render 0 GL errors");
        }

        check(ui.SetDispatchContext(leftCtx, 9u, 3u, 100u).IsOk() &&
              ui.SetBoundInt32(leftDoc, gen::HudBindStateFieldIds::kScore, 1).IsErr(), "old world rejected");
        check(ui.SetDispatchContext(rightCtx, 2u, 3u, 102u).IsOk() &&
              ui.SetBoundInt32(rightDoc, gen::HudBindStateFieldIds::kGold, 1).IsErr(), "old entity rejected");

        // Clean ordered shutdown so all GPU resources are released before CheckDeviceClean!
        check(ui.CloseDocument(leftCtx, leftDoc).IsOk(), "CloseDocument.left");
        check(ui.CloseDocument(rightCtx, rightDoc).IsOk(), "CloseDocument.right");
        check(ui.DestroyContext(leftCtx).IsOk(), "DestroyContext.left");
        check(ui.DestroyContext(rightCtx).IsOk(), "DestroyContext.right");
        ui.Shutdown();
        check(gpuRenderer.ShutdownAndVerify(), "gpuRenderer clean teardown");
        check(device.WaitIdle().IsOk(), "device WaitIdle after teardown");
        device.Poll();
        check(device.PollGlError() == 0u && !device.IsContextLost(), "post-teardown WebGL2 context clean");
    }

    const bool deviceClean = CheckDeviceClean(device);
    check(deviceClean, "device zero live resources");

    // Emit structured JSON report with all 4 real GPU readback frames (base64 RGBA8) + metrics.
    JsonOut j(alloc);
    j.Raw("{");
    j.Raw("\"ok\":"); j.Bool(failures == 0u);
    j.Raw(",\"workItem\":\"DATA-03\"");
    j.Raw(",\"stackBytes\":"); j.U64(stackBytes);
    j.Raw(",\"backend\":"); j.Str(backendName);
    j.Raw(",\"adapter\":"); j.Str(adapterName);
    j.Raw(",\"width\":"); j.U64(kWidth);
    j.Raw(",\"height\":"); j.U64(kHeight);
    j.Raw(",\"checks\":"); j.U64(checks);
    j.Raw(",\"failures\":"); j.U64(failures);
    j.Raw(",\"deviceClean\":"); j.Bool(deviceClean);
    j.Raw(",\"rasterizerBackend\":"); j.U64(rasterizerBackendKind);
    j.Raw(",\"glyphsRasterized\":"); j.U64(glyphsRasterized);
    j.Raw(",\"generatedTable\":{");
    j.Raw("\"typeName\":"); j.Str(gen::kTypes[0].name);
    j.Raw(",\"typeGuid\":"); j.U64(gen::kTypes[0].type_guid);
    j.Raw(",\"propertyCount\":"); j.U64(gen::kTypes[0].property_count);
    j.Raw(",\"methodCount\":"); j.U64(gen::kTypes[0].method_count);
    j.Raw(",\"scoreFieldId\":"); j.U64(gen::HudBindStateFieldIds::kScore);
    j.Raw(",\"goldFieldId\":"); j.U64(gen::HudBindStateFieldIds::kGold);
    j.Raw(",\"clicksFieldId\":"); j.U64(gen::HudBindStateFieldIds::kClicks);
    j.Raw("}");

    j.Raw(",\"dirtyRefresh\":{");
    j.Raw("\"idleLeftDeltaLayout\":"); j.U64(idleLeftDeltaLayout);
    j.Raw(",\"idleRightDeltaLayout\":"); j.U64(idleRightDeltaLayout);
    j.Raw(",\"scoreNotificationCount\":"); j.U64(scoreNotificationCount);
    j.Raw(",\"scoreLeftDeltaUpdatePass\":"); j.U64(scoreLeftDeltaUpdatePass);
    j.Raw(",\"scoreLeftDeltaLayoutCount\":"); j.U64(scoreLeftDeltaLayoutCount);
    j.Raw(",\"scoreLeftDeltaLayoutVersion\":"); j.U64(scoreLeftDeltaLayoutVersion);
    j.Raw(",\"scoreRightDeltaUpdatePass\":"); j.U64(scoreRightDeltaUpdatePass);
    j.Raw(",\"scoreRightDeltaLayoutCount\":"); j.U64(scoreRightDeltaLayoutCount);
    j.Raw(",\"scoreRightDeltaLayoutVersion\":"); j.U64(scoreRightDeltaLayoutVersion);
    j.Raw(",\"scoreDeltaGenerateString\":"); j.U64(scoreDeltaGenerateString);
    j.Raw(",\"leftDiffPixels\":"); j.U64(scoreLeftPanelDiff.diffPixels);
    j.Raw(",\"leftMaxChannel\":"); j.U64(scoreLeftPanelDiff.maxChannelDiff);
    j.Raw(",\"leftScoreDiffPixels\":"); j.U64(scoreLeftTextDiff.diffPixels);
    j.Raw(",\"rightDiffPixels\":"); j.U64(scoreRightPanelDiff.diffPixels);
    j.Raw(",\"rightMaxChannel\":"); j.U64(scoreRightPanelDiff.maxChannelDiff);
    j.Raw(",\"outsideLeftDiffPixels\":"); j.U64(scoreOutsideLeftDiff.diffPixels);
    j.Raw("}");

    j.Raw(",\"badBindingNegatives\":{");
    j.Raw("\"rejectedBinderCount\":"); j.U64(rejectedBadBindings);
    j.Raw(",\"rejectedProductionTables\":"); j.U64(rejectedProductionTables);
    j.Raw(",\"missingFieldCode\":"); j.U64(static_cast<uint64_t>(errMissingField.code));
    j.Raw(",\"badFieldIdCode\":"); j.U64(static_cast<uint64_t>(errBadFieldId.code));
    j.Raw(",\"typeConflictScoreCode\":"); j.U64(static_cast<uint64_t>(errTypeConflictScore.code));
    j.Raw(",\"typeConflictBonusCode\":"); j.U64(static_cast<uint64_t>(errTypeConflictBonus.code));
    j.Raw(",\"missingActionCode\":"); j.U64(static_cast<uint64_t>(errMissingAction.code));
    j.Raw(",\"writeTypeConflictCode\":"); j.U64(static_cast<uint64_t>(errWriteTypeConflict.code));
    j.Raw(",\"writeUnknownIdCode\":"); j.U64(static_cast<uint64_t>(errWriteUnknownId.code));
    j.Raw(",\"directMissingCode\":"); j.U64(static_cast<uint64_t>(directMissingCode));
    j.Raw(",\"directTypeConflictCode\":"); j.U64(static_cast<uint64_t>(directTypeConflictCode));
    j.Raw(",\"directDupRegCode\":"); j.U64(static_cast<uint64_t>(directDupRegCode));
    j.Raw(",\"badDocLoadCode\":"); j.U64(static_cast<uint64_t>(badDocLoadCode));
    j.Raw(",\"postBadBindFullDiffPixels\":"); j.U64(badBindFullDiff.diffPixels);
    j.Raw("}");

    j.Raw(",\"recoveryClick\":{");
    j.Raw("\"claimActionRegCount\":"); j.U64(claimActionRegCount);
    j.Raw(",\"drainedOnFirstClick\":"); j.U64(drainedOnFirstClick);
    j.Raw(",\"clicks\":"); j.U64(finalClicks);
    j.Raw(",\"gold\":"); j.I32(finalGold);
    j.Raw(",\"score\":"); j.I32(finalScore);
    j.Raw(",\"clickLeftDeltaLayoutCount\":"); j.U64(clickLeftDeltaLayoutCount);
    j.Raw(",\"clickRightDeltaLayoutCount\":"); j.U64(clickRightDeltaLayoutCount);
    j.Raw(",\"rightClickDiffPixels\":"); j.U64(clickRightPanelDiff.diffPixels);
    j.Raw(",\"rightGoldClickDiffPixels\":"); j.U64(clickRightGoldDiff.diffPixels);
    j.Raw(",\"rightClicksClickDiffPixels\":"); j.U64(clickRightClicksDiff.diffPixels);
    j.Raw(",\"leftClickDiffPixels\":"); j.U64(clickLeftPanelDiff.diffPixels);
    j.Raw("}");

    j.Raw(",\"frames\":[");
    for (uint32_t i = 0u; i < kFrameCount; ++i) {
        if (i > 0u) j.Raw(",");
        const FrameCaptureMeta& m = frames[i];
        j.Raw("{");
        j.Raw("\"index\":"); j.U64(i);
        j.Raw(",\"name\":"); j.Str(m.name);
        j.Raw(",\"score\":"); j.I32(m.score);
        j.Raw(",\"gold\":"); j.I32(m.gold);
        j.Raw(",\"clicks\":"); j.I32(m.clicks);
        j.Raw(",\"leftUpdatePassCount\":"); j.U64(m.leftUpdatePassCount);
        j.Raw(",\"leftLayoutCount\":"); j.U64(m.leftLayoutCount);
        j.Raw(",\"leftLayoutVersion\":"); j.U64(m.leftLayoutVersion);
        j.Raw(",\"rightUpdatePassCount\":"); j.U64(m.rightUpdatePassCount);
        j.Raw(",\"rightLayoutCount\":"); j.U64(m.rightLayoutCount);
        j.Raw(",\"rightLayoutVersion\":"); j.U64(m.rightLayoutVersion);
        j.Raw(",\"generateStringCalls\":"); j.U64(m.generateStringCalls);
        j.Raw(",\"drawCalls\":"); j.U64(m.drawCalls);
        j.Raw(",\"meshVertices\":"); j.U64(m.meshVertices);
        j.Raw(",\"leftInkPixels\":"); j.U64(m.leftInkPixels);
        j.Raw(",\"rightInkPixels\":"); j.U64(m.rightInkPixels);
        j.Raw(",\"dom\":{");
        j.Raw("\"left_score\":"); j.Str(m.domLeftScore.View());
        j.Raw(",\"left_hint\":"); j.Str(m.domLeftMirror.View());
        j.Raw(",\"right_gold\":"); j.Str(m.domRightGold.View());
        j.Raw(",\"right_clicks\":"); j.Str(m.domRightClicks.View());
        j.Raw(",\"claim_btn\":"); j.Str(m.domClaimBtn.View());
        j.Raw("}");
        j.Raw(",\"rects\":{");
        j.Raw("\"left_panel\":"); j.Rect(m.leftPanelRect);
        j.Raw(",\"left_score\":"); j.Rect(m.leftScoreRect);
        j.Raw(",\"right_panel\":"); j.Rect(m.rightPanelRect);
        j.Raw(",\"right_gold\":"); j.Rect(m.rightGoldRect);
        j.Raw(",\"right_clicks\":"); j.Rect(m.rightClicksRect);
        j.Raw(",\"claim_btn\":"); j.Rect(m.claimBtnRect);
        j.Raw("}");
        j.Raw(",\"rgbaSha256\":"); j.Str(m.rgbaSha256);
        j.Raw(",\"rgbaBase64\":"); j.Base64(Span<const uint8_t>(gFrames[i], kImageBytes));
        j.Raw("}");
    }
    j.Raw("]}");

    if (!j.ok) {
        printf("FAIL [DATA03:%s] json report build OOM\n", backendName);
        return false;
    }
    outReportJson = static_cast<String&&>(j.buf);

    printf("DATA03_SUMMARY backend=%s checks=%u failures=%u glyphs=%llu leftDiff=%u rightDiff=%u "
           "leftDeltaLayout=%llu rightDeltaLayout=%llu deltaGenStr=%llu badBindDiff=%u "
           "clicks=%u gold=%d clickLeftLayout=%llu clickRightLayout=%llu rightClickDiff=%u leftClickDiff=%u\n",
           backendName, checks, failures, static_cast<unsigned long long>(glyphsRasterized),
           scoreLeftPanelDiff.diffPixels, scoreRightPanelDiff.diffPixels,
           static_cast<unsigned long long>(scoreLeftDeltaLayoutCount),
           static_cast<unsigned long long>(scoreRightDeltaLayoutCount),
           static_cast<unsigned long long>(scoreDeltaGenerateString),
           badBindFullDiff.diffPixels, finalClicks, finalGold,
           static_cast<unsigned long long>(clickLeftDeltaLayoutCount),
           static_cast<unsigned long long>(clickRightDeltaLayoutCount),
           clickRightPanelDiff.diffPixels, clickLeftPanelDiff.diffPixels);
    return failures == 0u;
}

} // namespace nova::data03
