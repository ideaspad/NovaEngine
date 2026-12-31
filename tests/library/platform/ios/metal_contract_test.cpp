// ============================================================================
// HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED
// ============================================================================
// Host-executable contract test for the NovaEngine SPEC-010 (LIB) iOS Metal
// graphics backend (metal.mm) and MSL 2.4 quad shaders (quad_metal.metal).
//
// Scope:
//   - Verifies shader source contracts (MSL 2.4 ASCII hygiene, vertex attribute
//     slots 0..3, [[stage_in]], [[position]], [[flat]], [[texture(0)]], exact
//     texel read, zero sampler dependency).
//   - Verifies metal.mm source contracts (iPhoneOS/non-simulator guard, zero
//     STL per ADR-0012, all 8 LIB backend hooks, BGRA8/framebufferOnly/main-
//     thread/@autoreleasepool invariants).
//   - Verifies Vertex/Pipeline/NDC ABI contracts against graphics_internal.hpp
//     and vertices.cpp top-left NDC convention.
//   - Verifies RHI Metal 4-layer capability admission (ADR-0031: iOS 15.0+,
//     Apple3..Apple9), binding remaps, swapchain/surface/readback/unpack rules,
//     and DeviceSession epoch/generation invalidation across loss & recovery.
//   - With NOVA_GRAPHICS_METAL, records production render.cpp submissions on
//     DeviceBase. The recorder has no GPU, textures with pixels, or drawable.
//
// Non-claim:
//   This test runs on Windows/Linux hosts only. It does NOT compile metal.mm
//   or quad_metal.metal with Xcode 27 / Apple metal compiler and does NOT
//   execute on macOS, iOS Simulator, or physical iPhone/iPad hardware.
//   Full Xcode 27 compilation, AIR/metallib baking, and physical iPhoneOS arm64
//   GPU verification remain MAC-HANDOFF-REQUIRED.
//
// Strictly zero STL (ADR-0012). Compiles with -fno-exceptions -fno-rtti / /GR- /EHs-c-.
// ============================================================================

#include "backends/metal/metal_contract.hpp"
#include "backends/metal/metal_device.hpp"
#include "graphics_internal.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

#if defined(NOVA_GRAPHICS_METAL)
// Host-only command recorder. No resource service or Objective-C translation
// units are linked into this executable. Render only borrows the opaque store.
namespace nova::resources {
struct Store {};
}
namespace nova::graphics::detail {
namespace {
class CaptureSurface final : public rhi::ISurface {
public:
    rhi::Extent2D Extent() const noexcept override { return {7, 3}; }
    rhi::SurfaceState State() const noexcept override { return rhi::SurfaceState::Active; }
    rhi::Format PreferredFormat() const noexcept override { return rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}
};

class Recorder final : public rhi::DeviceBase {
public:
    Recorder(AllocatorContext allocator, const rhi::metal::CapabilityState& caps) noexcept
        : DeviceBase(allocator, caps.effectiveCaps, {}), m_capsForProbe(caps) {}

    rhi::FormatCapabilities GetFormatCapabilities(rhi::Format format) const noexcept override {
        return rhi::metal::ToPublicFormatCapabilities(rhi::metal::QueryFormat(m_capsForProbe, format));
    }
    Result<rhi::SwapchainHandle> CreateSwapchain(const rhi::SwapchainDesc& desc) override {
        creatingImages = true;
        const auto result = DeviceBase::CreateSwapchain(desc);
        creatingImages = false;
        return result;
    }
    Result<rhi::TextureHandle> CreateTexture(const rhi::TextureDesc& desc) override {
        const auto code = rhi::metal::ValidateTextureDescForMetal(m_capsForProbe, desc, creatingImages);
        return code == ErrorCode::Ok ? DeviceBase::CreateTexture(desc)
                                     : Result<rhi::TextureHandle>::Failure(Error{code});
    }
    Result<rhi::RenderPipelineHandle> CreateRenderPipeline(const rhi::RenderPipelineDesc& desc) override {
        const auto code = rhi::metal::ValidateRenderPipelineForMetal(
            m_capsForProbe, desc.sampleCount, static_cast<uint32_t>(desc.colorTargets.Size()), desc.colorTargets.Data(),
            desc.depthStencil.format, static_cast<uint32_t>(desc.vertexLayout.buffers.Size()),
            static_cast<uint32_t>(desc.vertexLayout.attributes.Size()));
        return code == ErrorCode::Ok ? DeviceBase::CreateRenderPipeline(desc)
                                     : Result<rhi::RenderPipelineHandle>::Failure(Error{code});
    }
    Result<rhi::TextureViewHandle> CreateTextureView(rhi::TextureHandle texture,
                                                    const rhi::TextureViewDesc& desc) override {
        if (failView) {
            return Result<rhi::TextureViewHandle>::Failure(Error{ErrorCode::OutOfMemory});
        }
        return DeviceBase::CreateTextureView(texture, desc);
    }
    Result<void> WriteBuffer(rhi::BufferHandle buffer, uint64_t offset, Span<const uint8_t> bytes) override {
        writeData = bytes.Data();
        writeBytes = bytes.Size();
        if (bytes.Size() >= sizeof(vertices)) {
            memcpy(vertices, bytes.Data() + bytes.Size() - sizeof(vertices), sizeof(vertices));
        }
        if (directWrite) {
            // Mirror MetalDevice's direct buffer validation. Its private blit
            // does not allocate from DeviceBase's 4 MiB CPU upload ring.
            return ValidateAndTrackDirectBufferWrite(buffer, offset, bytes.Size());
        }
        return DeviceBase::WriteBuffer(buffer, offset, bytes);
    }
    void OnSubmissionPublished(rhi::SubmissionToken, const rhi::CommandBuffer& commands) noexcept override {
        passes = draws = reads = presents = 0;
        auto reader = commands.Reader();
        rhi::CommandRecordView record{};
        while (reader.Next(record)) {
            if (record.op == rhi::CommandOp::BeginRenderPass) {
                const auto* pass = record.TryAs<rhi::CommandBeginRenderPassPayload>();
                if (passes < 2) {
                    colors[passes] = pass->colorAttachments[0];
                }
                ++passes;
            } else if (record.op == rhi::CommandOp::SetPipeline) {
                pipeline = record.TryAs<rhi::CommandSetPipelinePayload>()->pipeline;
            } else if (record.op == rhi::CommandOp::SetBindGroup) {
                group = record.TryAs<rhi::CommandSetBindGroupPayload>()->bindGroup;
            } else if (record.op == rhi::CommandOp::Draw) {
                draw = *record.TryAs<rhi::CommandDrawPayload>();
                ++draws;
            }
        }
    }
    rhi::metal::CapabilityState m_capsForProbe;
    bool creatingImages = false;
    bool failView = false;
    bool failRead = false;
    bool directWrite = false;
    uint32_t passes = 0;
    uint32_t draws = 0;
    uint32_t reads = 0;
    uint32_t presents = 0;
    rhi::RenderPassColorAttachment colors[2]{};
    rhi::RenderPipelineHandle pipeline{};
    rhi::BindGroupHandle group{};
    rhi::CommandDrawPayload draw{};
    Vertex vertices[6]{};
    const uint8_t* writeData = nullptr;
    size_t writeBytes = 0;
};
} // namespace

Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    const auto acquired = backend.gpu->AcquireNextImage(backend.chain);
    if (acquired.IsErr()) {
        return Status::Unavailable;
    }
    image = acquired.Value();
    return Status::Ok;
}

Status ReadPixels(Backend& backend, const rhi::SwapchainImage& image, Pixels, rhi::SubmissionToken ticket) noexcept {
    auto& gpu = *static_cast<Recorder*>(backend.gpu);
    const auto& source = backend.capture;
    const auto view = gpu.GetTextureViewTexture(source.view);
    const auto bindings = gpu.GetBindGroupEntries(source.group);
    if (gpu.passes != 2 || gpu.presents || gpu.colors[0].view != source.view || gpu.colors[1].view != image.view ||
        view.IsErr() || view.Value() != source.texture || source.texture == image.texture ||
        bindings.IsErr() || bindings.Value()->Size() != 1 ||
        bindings.Value()->Data()[0].resource.handle != source.view.value ||
        gpu.group != source.group || gpu.pipeline != source.copy || ticket != gpu.LastSubmittedToken() ||
        gpu.WaitIdle().IsErr() || !gpu.IsComplete(ticket)) {
        return Status::Stale;
    }
    ++gpu.reads;
    return gpu.failRead ? Status::Failed : Status::Ok;
}

Status PresentTarget(Backend& backend, const rhi::SwapchainImage& image, rhi::SubmissionToken token) noexcept {
    auto& gpu = *static_cast<Recorder*>(backend.gpu);
    ++gpu.presents;
    return gpu.Present(backend.chain, image, token).IsOk() ? Status::Ok : Status::Failed;
}

int TestCaptureCommands(AllocatorContext allocator) noexcept {
    const auto caps = rhi::metal::NegotiateCapabilities(
        rhi::metal::MakeAppleFamilyReferenceProbe(rhi::metal::AppleGpuFamily::Apple3));
    CaptureSurface surface;
    Recorder gpu(allocator, caps);
    Config config{};
    config.surface.width = 7;
    config.surface.height = 3;
    resources::Store store;
    Display display(store, config);
    auto& backend = display.backend;
    backend.gpu = &gpu;
    rhi::SwapchainDesc desc{};
    desc.surface = &surface;
    desc.width = 7;
    desc.height = 3;
    desc.format = rhi::Format::RGBA8Unorm;
    const auto chain = gpu.CreateSwapchain(desc);
    if (chain.IsErr() || CreatePipeline(display) != Status::Ok) {
        return 70;
    }
    backend.chain = chain.Value();
    Packet packet(allocator);
    if (!packet.vertices.Reserve(4)) {
        return 83;
    }
    Receipt receipt{};
    uint8_t bytes[7 * 3 * 4]{};
    const Pixels pixels{bytes, sizeof(bytes)};
    const auto& capture = backend.capture;
    if (Render(display, packet, {}, receipt) != Status::Ok || gpu.passes != 1 || gpu.draws || gpu.reads ||
        gpu.presents != 1 || capture.texture || capture.copy || receipt.readback != Status::Unavailable) {
        return 71;
    }
    gpu.failView = true;
    if (Render(display, packet, pixels, receipt) != Status::Capacity || !capture.texture || capture.view ||
        capture.group || gpu.LastSubmittedToken().value != 1) {
        return 72;
    }
    gpu.failView = false;
    const auto texture = capture.texture;
    if (Render(display, packet, pixels, receipt) != Status::Ok || gpu.reads != 1 || gpu.presents != 1 ||
        receipt.readback != Status::Ok || receipt.present != Status::Ok || receipt.token.value != 2 ||
        capture.texture != texture || gpu.draws != 1 || receipt.drawCalls || gpu.draw.vertexCount != 6 ||
        gpu.draw.firstVertex || packet.vertices.Size() || display.stats.vertexBytes != sizeof(QuadVertices) ||
        gpu.colors[0].loadOp != rhi::LoadOp::Clear || gpu.colors[0].storeOp != rhi::StoreOp::Store) {
        return 73;
    }
    const auto copy = gpu.GetRenderPipelineInfo(capture.copy);
    const auto scene = gpu.GetRenderPipelineInfo(display.pipeline.raster);
    const auto source = gpu.GetTextureDesc(texture);
    if (scene.IsErr() || !scene.Value()->colorTargets[0].blend.enabled ||
        copy.IsErr() || copy.Value()->colorTargets[0].blend.enabled || source.IsErr() ||
        source.Value().format != rhi::Format::RGBA8Unorm ||
        source.Value().usage != (rhi::TextureUsage::Sampled | rhi::TextureUsage::ColorAttachment |
                                 rhi::TextureUsage::CopySrc)) {
        return 74;
    }
    constexpr uint32_t coords[][2]{{0, 0}, {7, 0}, {0, 3}, {0, 3}, {7, 0}, {7, 3}};
    for (uint32_t i = 0; i < 6; ++i) {
        const auto& v = gpu.vertices[i];
        if (v.x != (coords[i][0] ? 1.f : -1.f) || v.y != (coords[i][1] ? -1.f : 1.f) ||
            v.u != static_cast<float>(coords[i][0]) || v.v != static_cast<float>(coords[i][1]) ||
            v.bounds[0] || v.bounds[1] || v.bounds[2] != 6 || v.bounds[3] != 2 ||
            v.rgba[0] != 1 || v.rgba[1] != 1 || v.rgba[2] != 1 || v.rgba[3] != 1) {
            return 75;
        }
    }
    // A separate sampled texture supplies a real scene draw before the copy.
    rhi::TextureDesc sampled{};
    sampled.extent = {1, 1, 1};
    sampled.format = rhi::Format::RGBA8Unorm;
    sampled.usage = rhi::TextureUsage::Sampled;
    const auto input = gpu.CreateTexture(sampled);
    if (input.IsErr()) {
        return 76;
    }
    const auto view = gpu.CreateTextureView(input.Value(), {});
    if (view.IsErr()) {
        return 77;
    }
    const rhi::BindGroupEntry binding{0, rhi::BindGroupResource::FromTextureView(view.Value())};
    const auto group = gpu.CreateBindGroup({{}, display.pipeline.layout, {&binding, 1}});
    if (group.IsErr() || !display.images.Reserve(1) || !packet.quads.Reserve(3) ||
        !display.images.TryEmplaceBack() || !packet.quads.TryEmplaceBack() || !packet.vertices.TryEmplaceBack()) {
        return 78;
    }
    display.images[0].pool = Pool::Current;
    display.images[0].group = group.Value();
    packet.quads[0].texture = 0;
    packet.quads[0].clip = {0, 0, 7, 3};
    gpu.failRead = true;
    if (Render(display, packet, pixels, receipt) != Status::Ok || receipt.readback != Status::Failed ||
        receipt.present != Status::Ok || gpu.reads != 1 || gpu.draws != 2 || gpu.draw.firstVertex != 6 ||
        display.images[0].last != gpu.LastSubmittedToken() || capture.texture != texture) {
        return 79;
    }
    gpu.failRead = false;
    if (Render(display, packet, {}, receipt) != Status::Ok || gpu.passes != 1 || gpu.reads || gpu.draws != 1 ||
        gpu.pipeline != display.pipeline.raster || receipt.readback != Status::Unavailable ||
        gpu.WaitIdle().IsErr() || ReleaseMetalCapture(backend) != Status::Ok ||
        capture.texture || capture.view || capture.group || gpu.GetTextureDesc(texture).IsOk()) {
        return 80;
    }
    if (Render(display, packet, pixels, receipt) != Status::Ok || texture == capture.texture ||
        receipt.readback != Status::Ok || receipt.present != Status::Ok || gpu.reads != 1) {
        return 81;
    }
    // Coalesce adjacent records only within a run, even with identical scissor and binding.
    if (!packet.quads.TryPushBack(packet.quads[0]) || !packet.quads.TryPushBack(packet.quads[0]) ||
        !packet.vertices.TryEmplaceBack() || !packet.vertices.TryEmplaceBack()) {
        return 84;
    }
    packet.quads[1].run = packet.quads[2].run = 1;
    const uint64_t live = display.stats.vertexBytes;
    if (Render(display, packet, {}, receipt) != Status::Ok || gpu.draws != 2 || receipt.drawCalls != 2 ||
        gpu.draw.firstVertex != 6 || gpu.draw.vertexCount != 12 ||
        gpu.writeData != reinterpret_cast<const uint8_t*>(packet.vertices.Data()) ||
        gpu.writeBytes != 3 * sizeof(QuadVertices) || display.stats.vertexBytes != live + gpu.writeBytes ||
        display.stats.peakVertexBytes != display.stats.vertexBytes) {
        return 85;
    }
    // A full default-sized run needs exactly one contiguous 18 MiB upload.
    const uint32_t count = display.limits.records;
    if (!packet.quads.Reserve(count) || !packet.vertices.Reserve(count + 1)) {
        return 86;
    }
    packet.quads[0].run = 1;
    while (packet.quads.Size() < count) {
        if (!packet.quads.TryPushBack(packet.quads[0]) || !packet.vertices.TryEmplaceBack()) {
            return 87;
        }
    }
    gpu.directWrite = true;
    if (Render(display, packet, {}, receipt) != Status::Ok || gpu.draws != 1 || receipt.drawCalls != 1 ||
        gpu.draw.firstVertex || gpu.draw.vertexCount != count * kVertices ||
        gpu.writeData != reinterpret_cast<const uint8_t*>(packet.vertices.Data()) ||
        gpu.writeBytes != count * sizeof(QuadVertices)) {
        return 88;
    }
    // Also exercise the unmodified CPU upload ring. Rejection must release
    // the temporary buffer, with no new ticket or retained capture quad.
    gpu.directWrite = false;
    const auto ticket = gpu.LastSubmittedToken();
    const auto before = display.stats.vertexBytes;
    if (Render(display, packet, pixels, receipt) != Status::Capacity || gpu.LastSubmittedToken() != ticket ||
        display.stats.vertexBytes != before || packet.vertices.Size() != count) {
        return 89;
    }
    DestroyPipeline(display);
    return capture.texture || capture.copy ? 82 : 0;
}
} // namespace nova::graphics::detail
#endif

namespace {

using nova::AllocatorContext;
using nova::Array;
using nova::ErrorCode;
using nova::HeapAllocator;
using nova::Span;
using nova::rhi::u8;
using nova::rhi::u32;
using nova::rhi::u64;
using nova::rhi::usize;

namespace rhi = nova::rhi;
namespace metal = nova::rhi::metal;
namespace gfx = nova::graphics;
namespace gd = nova::graphics::detail;

// ----------------------------------------------------------------------------
// Compile-time ABI & ADR-0031 baseline invariants
// ----------------------------------------------------------------------------

static_assert(sizeof(gd::Vertex) == 48u, "Quad Vertex stride must remain 48 bytes for MSL attribute layout");
static_assert(offsetof(gd::Vertex, x) == 0u, "Vertex.x must reside at offset 0 (attribute 0)");
static_assert(offsetof(gd::Vertex, y) == 4u, "Vertex.y must reside at offset 4 (attribute 0)");
static_assert(offsetof(gd::Vertex, u) == 8u, "Vertex.u must reside at offset 8 (attribute 1)");
static_assert(offsetof(gd::Vertex, v) == 12u, "Vertex.v must reside at offset 12 (attribute 1)");
static_assert(offsetof(gd::Vertex, rgba) == 16u, "Vertex.rgba must reside at offset 16 (attribute 2)");
static_assert(offsetof(gd::Vertex, bounds) == 32u, "Vertex.bounds must reside at offset 32 (attribute 3)");
static_assert(std::is_standard_layout_v<gd::Vertex>, "Quad Vertex must be standard-layout");
static_assert(std::is_trivially_copyable_v<gd::Vertex>, "Quad Vertex must be trivially copyable");

static_assert(metal::kMinimumIosMajor == 15u && metal::kMinimumIosMinor == 0u,
              "ADR-0031 requires iOS 15.0+ deployment floor");
static_assert(metal::kMinimumAppleGpuFamily == metal::AppleGpuFamily::Apple3,
              "ADR-0031 requires MTLGPUFamilyApple3 minimum");
static_assert(!metal::UnopenedMetalCaps().limits.isLiveHardwareReport,
              "Unopened Metal device must never claim live hardware report");
static_assert(!metal::UnopenedMetalCaps().limits.supportsAsyncReadback,
              "Metal baseline must not advertise unimplemented async readback");

// ----------------------------------------------------------------------------
// Zero-STL file reader and substring helpers
// ----------------------------------------------------------------------------

#if defined(_MSC_VER)
using PathChar = wchar_t;
constexpr PathChar kContractFile[] = L"" __FILE__;
#else
using PathChar = char;
constexpr PathChar kContractFile[] = __FILE__;
#endif

[[nodiscard]] bool ReadTextFile(const PathChar* path, Array<char>& out) noexcept {
    if (!path || !path[0]) {
        return false;
    }
    FILE* file = nullptr;
#if defined(_MSC_VER)
    if (_wfopen_s(&file, path, L"rb") != 0 || !file) {
        return false;
    }
#else
    file = fopen(path, "rb");
    if (!file) {
        return false;
    }
#endif
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    const long length = ftell(file);
    if (length <= 0 || length > 4 * 1024 * 1024 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    const usize size = static_cast<usize>(length);
    out.Clear();
    if (!out.Reserve(size + 1u)) {
        fclose(file);
        return false;
    }
    for (usize i = 0; i < size + 1u; ++i) {
        if (!out.TryPushBack('\0')) {
            fclose(file);
            return false;
        }
    }
    const usize readCount = fread(out.Data(), 1u, size, file);
    fclose(file);
    if (readCount != size) {
        out.Clear();
        return false;
    }
    out[size] = '\0';
    return true;
}

[[nodiscard]] bool HasEmbeddedNul(const Array<char>& text) noexcept {
    if (text.Size() < 2u) {
        return true;
    }
    const usize payloadLen = text.Size() - 1u;
    for (usize i = 0; i < payloadLen; ++i) {
        if (text[i] == '\0') {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsPureAscii(const Array<char>& text) noexcept {
    if (text.Size() < 2u) {
        return false;
    }
    const usize payloadLen = text.Size() - 1u;
    for (usize i = 0; i < payloadLen; ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch == 0u || ch > 0x7Fu) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool Contains(const Array<char>& haystack, const char* needle) noexcept {
    if (haystack.IsEmpty() || !needle) {
        return false;
    }
    return strstr(haystack.Data(), needle) != nullptr;
}

// Keep the native character width for both __FILE__ and command-line paths.
// Only the fixed repository-relative suffix is ASCII.
constexpr usize kFileUnits = sizeof(kContractFile) / sizeof(PathChar);
template <usize N>
[[nodiscard]] bool SourcePath(const char (&suffix)[N], PathChar (&path)[kFileUnits + N]) noexcept {
    usize end = kFileUnits - 1u;
    // Strip tests/library/platform/ios/metal_contract_test.cpp.
    int remaining = 5;
    while (end && remaining > 0) {
        --end;
        if (kContractFile[end] == '/' || kContractFile[end] == '\\') {
            --remaining;
        }
    }
    if (remaining != 0) {
        return false;
    }
    memcpy(path, kContractFile, (end + 1u) * sizeof(PathChar));
    for (usize i = 0; i < N; ++i) {
        path[end + 1u + i] = static_cast<PathChar>(suffix[i]);
    }
    return true;
}

// ----------------------------------------------------------------------------
// 1. MSL 2.4 quad shader source contract
// ----------------------------------------------------------------------------

[[nodiscard]] int TestQuadMetalShaderContract(const PathChar* shaderPath, AllocatorContext alloc) noexcept {
    Array<char> source(alloc);
    if (!ReadTextFile(shaderPath, source)) {
        fprintf(stderr, "[FAIL] Unable to read quad_metal.metal\n");
        return 10;
    }
    if (HasEmbeddedNul(source) || !IsPureAscii(source)) {
        fprintf(stderr, "[FAIL] quad_metal.metal must be pure ASCII without embedded NULs\n");
        return 11;
    }

    const char* requiredTokens[] = {
        "#include <metal_stdlib>",
        "using namespace metal;",
        "float2 clipXY [[attribute(0)]];",
        "float2 pixel [[attribute(1)]];",
        "float4 tint [[attribute(2)]];",
        "float4 bounds [[attribute(3)]];",
        "float4 position [[position]];",
        "float4 bounds [[flat]];",
        "vertex QuadVaryings vs(QuadVertex in [[stage_in]])",
        "out.position = float4(in.clipXY, 0.0f, 1.0f);",
        "fragment float4 ps(QuadVaryings in [[stage_in]],",
        "texture2d<float, access::sample> uTexture [[texture(0)]])",
        "clamp(floor(in.pixel), in.bounds.xy, in.bounds.zw)",
        "uTexture.read(uint2(texel), 0) * in.tint",
    };
    for (usize i = 0; i < sizeof(requiredTokens) / sizeof(requiredTokens[0]); ++i) {
        if (!Contains(source, requiredTokens[i])) {
            fprintf(stderr, "[FAIL] quad_metal.metal missing required MSL 2.4 contract token: %s\n",
                    requiredTokens[i]);
            return 12;
        }
    }

    // Forbidden tokens: sampler slot (not declared in D3D12/Metal quad layout),
    // MSL 3.0 mesh/object stages, or Y-flip that would invert vertices.cpp NDC.
    const char* forbiddenTokens[] = {
        "[[sampler(",
        "[[stage_in]] [[buffer(",
        "mesh ",
        "object ",
        "-in.clipXY.y",
    };
    for (usize i = 0; i < sizeof(forbiddenTokens) / sizeof(forbiddenTokens[0]); ++i) {
        if (Contains(source, forbiddenTokens[i])) {
            fprintf(stderr, "[FAIL] quad_metal.metal contains forbidden token: %s\n", forbiddenTokens[i]);
            return 13;
        }
    }
    return 0;
}

// ----------------------------------------------------------------------------
// 2. metal.mm LIB backend source & zero-STL contract
// ----------------------------------------------------------------------------

[[nodiscard]] int TestMetalBackendSourceContract(const PathChar* backendPath, AllocatorContext alloc) noexcept {
    Array<char> source(alloc);
    if (!ReadTextFile(backendPath, source)) {
        fprintf(stderr, "[FAIL] Unable to read metal.mm\n");
        return 20;
    }
    if (HasEmbeddedNul(source) || !IsPureAscii(source)) {
        fprintf(stderr, "[FAIL] metal.mm must be pure ASCII without embedded NULs\n");
        return 21;
    }

    const char* requiredTokens[] = {
        "#include \"graphics_internal.hpp\"",
        "#include \"backends/metal/metal_device.hpp\"",
        "#if !TARGET_OS_IOS || TARGET_OS_SIMULATOR",
        "Status OpenBackend(",
        "void CloseBackend(",
        "Status ResizeTarget(",
        "Status AcquireTarget(",
        "Status PresentTarget(",
        "Status ReadPixels(",
        "bool ConfirmLost(",
        "bool PollShutdown(",
        "backend.pollShutdown = PollShutdown;",
        "MTLPixelFormatBGRA8Unorm",
        "framebufferOnly",
        "[NSThread isMainThread]",
        "@autoreleasepool",
        "rhi::Format::RGBA8Unorm",
        "rhi::TextureUsage::Present",
        "Status::Unsupported",
    };
    for (usize i = 0; i < sizeof(requiredTokens) / sizeof(requiredTokens[0]); ++i) {
        if (!Contains(source, requiredTokens[i])) {
            fprintf(stderr, "[FAIL] metal.mm missing required contract token: %s\n", requiredTokens[i]);
            return 22;
        }
    }

    // ADR-0012 zero-STL check on metal.mm: reject standard container/string/smart-pointer headers.
    const char* forbiddenStl[] = {
        "<vector>",      "<string>",     "<string_view>", "<memory>",     "<map>",
        "<unordered_map>", "<set>",      "<unordered_set>", "<algorithm>", "<functional>",
        "<optional>",    "<variant>",    "<iostream>",    "<sstream>",    "<fstream>",
        "<array>",       "<list>",       "<deque>",       "<queue>",      "<stack>",
        "<tuple>",       "<regex>",      "std::vector",   "std::string",  "std::unique_ptr",
        "std::shared_ptr", "std::function",
    };
    for (usize i = 0; i < sizeof(forbiddenStl) / sizeof(forbiddenStl[0]); ++i) {
        if (Contains(source, forbiddenStl[i])) {
            fprintf(stderr, "[FAIL] metal.mm violates ADR-0012 zero-STL rule: %s\n", forbiddenStl[i]);
            return 23;
        }
    }
    return 0;
}

// ----------------------------------------------------------------------------
// 3. Vertex / NDC / Texel-clamp math parity with vertices.cpp and quad_metal.metal
// ----------------------------------------------------------------------------

[[nodiscard]] bool ApproxEqual(float a, float b, float eps = 1e-5f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] int TestVerticesNdcAndMetalShaderMath() noexcept {
    // Replicates vertices.cpp exact NDC formula and verifies Metal's top-left
    // viewport convention (+Y up in NDC -> y=0 at top of MTLViewport) requires
    // float4(clipXY, 0.0f, 1.0f) with NO Y-inversion.
    constexpr u32 kSurfaceW = 640u;
    constexpr u32 kSurfaceH = 360u;
    constexpr gfx::Rect kArea{40u, 20u, 200u, 100u};
    const double scaleX = 2.0 / static_cast<double>(kSurfaceW);
    const double scaleY = 2.0 / static_cast<double>(kSurfaceH);

    // Top-left of full surface (0, 0) -> NDC (-1, +1) -> MTLViewport top-left (0, 0).
    const float topLeftX = static_cast<float>(0.0 * scaleX - 1.0);
    const float topLeftY = static_cast<float>(1.0 - 0.0 * scaleY);
    if (!ApproxEqual(topLeftX, -1.0f) || !ApproxEqual(topLeftY, 1.0f)) {
        return 30;
    }

    // Bottom-right of full surface (W, H) -> NDC (+1, -1) -> MTLViewport bottom-right (W, H).
    const float bottomRightX = static_cast<float>(static_cast<double>(kSurfaceW) * scaleX - 1.0);
    const float bottomRightY = static_cast<float>(1.0 - static_cast<double>(kSurfaceH) * scaleY);
    if (!ApproxEqual(bottomRightX, 1.0f) || !ApproxEqual(bottomRightY, -1.0f)) {
        return 31;
    }

    // Sub-viewport top-left (area.x, area.y) maps back to exact pixel (40, 20)
    // under Metal viewport transform: winX = (ndcX * 0.5 + 0.5) * W, winY = (-ndcY * 0.5 + 0.5) * H.
    const float subClipX = static_cast<float>(static_cast<double>(kArea.x) * scaleX - 1.0);
    const float subClipY = static_cast<float>(1.0 - static_cast<double>(kArea.y) * scaleY);
    const float winX = (subClipX * 0.5f + 0.5f) * static_cast<float>(kSurfaceW);
    const float winY = (-subClipY * 0.5f + 0.5f) * static_cast<float>(kSurfaceH);
    if (!ApproxEqual(winX, static_cast<float>(kArea.x), 1e-4f) ||
        !ApproxEqual(winY, static_cast<float>(kArea.y), 1e-4f)) {
        return 32;
    }

    // Verify quad_metal.metal texel clamping matches vertices.cpp inclusive bounds
    // for both normal and mirrored slices (exclusive endX/endY clamped to maxX/maxY).
    constexpr u32 kSliceX = 16u;
    constexpr u32 kSliceY = 32u;
    constexpr u32 kSliceW = 8u;
    constexpr u32 kSliceH = 4u;
    const float minX = static_cast<float>(kSliceX);
    const float minY = static_cast<float>(kSliceY);
    const float maxX = static_cast<float>(kSliceX + kSliceW - 1u);
    const float maxY = static_cast<float>(kSliceY + kSliceH - 1u);

    auto clampTexel = [&](float px, float py, u32& outX, u32& outY) noexcept {
        float tx = floorf(px);
        float ty = floorf(py);
        tx = tx < minX ? minX : (tx > maxX ? maxX : tx);
        ty = ty < minY ? minY : (ty > maxY ? maxY : ty);
        outX = static_cast<u32>(tx);
        outY = static_cast<u32>(ty);
    };

    u32 tx = 0u;
    u32 ty = 0u;
    // Exclusive end coordinate (24.0, 36.0) clamps to inclusive max (23, 35).
    clampTexel(24.0f, 36.0f, tx, ty);
    if (tx != 23u || ty != 35u) {
        return 33;
    }
    // Slight negative overshoot from interpolation clamps to inclusive min (16, 32).
    clampTexel(15.999f, 31.5f, tx, ty);
    if (tx != 16u || ty != 32u) {
        return 34;
    }
    return 0;
}

// ----------------------------------------------------------------------------
// 4. RHI Metal ADR-0031 admission, binding remaps, pipeline, surface & readback
// ----------------------------------------------------------------------------

[[nodiscard]] int TestMetalAdmissionAndPipelineContracts() noexcept {
    // 4a. Reject missing MTLDevice.
    {
        metal::DeviceProbe noDevice{};
        const metal::CapabilityState state = metal::NegotiateCapabilities(noDevice);
        if (state.admitted || state.ready || state.firstFailureStage != metal::AdmissionStage::Device ||
            state.failureCode != ErrorCode::UnsupportedPlatform) {
            return 40;
        }
    }

    // 4b. Reject iOS < 15.0 (ADR-0031 deployment floor).
    {
        const metal::DeviceProbe ios14 = metal::MakeAppleFamilyReferenceProbe(metal::AppleGpuFamily::Apple6, 14u, 8u);
        const metal::CapabilityState state = metal::NegotiateCapabilities(ios14);
        if (state.admitted || state.ready || state.firstFailureStage != metal::AdmissionStage::OsVersion ||
            state.failureCode != ErrorCode::UnsupportedPlatform) {
            return 41;
        }
    }

    // 4c. Reject Apple1 / Apple2 even on iOS 15.0+ (e.g., iPad mini 4 A8 per ADR-0031).
    {
        const metal::DeviceProbe apple2 = metal::MakeAppleFamilyReferenceProbe(metal::AppleGpuFamily::Apple2, 15u, 8u);
        const metal::CapabilityState state = metal::NegotiateCapabilities(apple2);
        if (state.admitted || state.ready || state.firstFailureStage != metal::AdmissionStage::GpuFamily ||
            state.failureCode != ErrorCode::UnsupportedPlatform) {
            return 42;
        }
    }

    // 4d. Admit Apple3..Apple9 on iOS 15.0+ and verify LIB quad pipeline + bindings.
    const metal::AppleGpuFamily supportedFamilies[] = {
        metal::AppleGpuFamily::Apple3, metal::AppleGpuFamily::Apple4, metal::AppleGpuFamily::Apple5,
        metal::AppleGpuFamily::Apple6, metal::AppleGpuFamily::Apple7, metal::AppleGpuFamily::Apple8,
        metal::AppleGpuFamily::Apple9,
    };
    for (usize i = 0; i < sizeof(supportedFamilies) / sizeof(supportedFamilies[0]); ++i) {
        const metal::DeviceProbe probe = metal::MakeAppleFamilyReferenceProbe(supportedFamilies[i], 15u, 0u);
        const metal::CapabilityState state = metal::NegotiateCapabilities(probe);
        if (!state.admitted || !state.ready || state.effectiveCaps.backend != rhi::BackendType::Metal ||
            !state.effectiveCaps.limits.isLiveHardwareReport || state.effectiveCaps.limits.supportsAsyncReadback) {
            return 43;
        }

        // Verify logical RGBA8 -> onscreen BGRA8 drawable alias contract.
        const metal::EffectiveFormatEntry rgba8 = metal::QueryFormat(state, rhi::Format::RGBA8Unorm);
        if (rgba8.status != rhi::CapabilityStatus::Supported ||
            rgba8.mapping != metal::FormatMappingKind::DrawableAliasBGRA8 ||
            !rgba8.effectiveUsage.sampled || !rgba8.effectiveUsage.renderAttachment ||
            !rgba8.effectiveUsage.blendable || !rgba8.effectiveUsage.copyDst) {
            return 44;
        }

        // Verify quad_metal.metal binding remaps:
        //   Vertex stage: 0 resource bindings (vertex buffer 0 is stage_in).
        //   Fragment stage: group 0, binding 0 -> SampledTexture (kind=2), texture(0).
        const rhi::Limits& limits = state.effectiveCaps.limits;
        if (!metal::ValidMapping(rhi::ShaderStage::Vertex, Span<const rhi::MetalBindingRemap>{}, limits)) {
            return 45;
        }
        const rhi::MetalBindingRemap quadFragBindings[] = {
            {0u, 0u, 0u, 2u, 0u},
        };
        if (!metal::ValidMapping(rhi::ShaderStage::Fragment, Span<const rhi::MetalBindingRemap>(quadFragBindings, 1u),
                                 limits)) {
            return 46;
        }
        // Negative binding remap check: skipped texture slot index=1 must be rejected.
        const rhi::MetalBindingRemap badFragBindings[] = {
            {0u, 0u, 0u, 2u, 1u},
        };
        if (metal::ValidMapping(rhi::ShaderStage::Fragment, Span<const rhi::MetalBindingRemap>(badFragBindings, 1u),
                                limits)) {
            return 47;
        }

        // Verify LIB quad RenderPipeline state (1x MSAA, RGBA8 alpha-blended, 1 VB, 4 attributes).
        rhi::ColorTargetState target{};
        target.format = rhi::Format::RGBA8Unorm;
        target.blend.enabled = true;
        target.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        target.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        if (metal::ValidateRenderPipelineForMetal(state, 1u, 1u, &target, rhi::Format::Undefined, 1u, 4u) !=
            ErrorCode::Ok) {
            return 48;
        }
        // MSAA > 1x must be rejected by baseline Metal backend.
        if (metal::ValidateRenderPipelineForMetal(state, 4u, 1u, &target, rhi::Format::Undefined, 1u, 4u) !=
            ErrorCode::UnsupportedPlatform) {
            return 49;
        }
    }
    return 0;
}

// ----------------------------------------------------------------------------
// 5. Surface, Swapchain, ReadPixels/Readback, and DeviceSession Loss/Recovery
// ----------------------------------------------------------------------------

[[nodiscard]] int TestSurfaceReadbackAndSessionContracts() noexcept {
    const metal::DeviceProbe probe = metal::MakeAppleFamilyReferenceProbe(metal::AppleGpuFamily::Apple7, 17u, 0u);
    const metal::CapabilityState state = metal::NegotiateCapabilities(probe);
    if (!state.ready) {
        return 50;
    }

    // 5a. Swapchain Present texture admission: allowed only during swapchain image creation.
    rhi::TextureDesc presentDesc{};
    presentDesc.dimension = rhi::TextureDimension::Dim2D;
    presentDesc.format = rhi::Format::RGBA8Unorm;
    presentDesc.extent = {1170u, 2532u, 1u};
    presentDesc.mipLevels = 1u;
    presentDesc.arrayLayers = 1u;
    presentDesc.sampleCount = 1u;
    presentDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Present;
    if (metal::ValidateTextureDescForMetal(state, presentDesc, true) != ErrorCode::Ok) {
        return 51;
    }
    if (metal::ValidateTextureDescForMetal(state, presentDesc, false) != ErrorCode::UnsupportedPlatform) {
        return 52;
    }
    // Oversized texture beyond effective 4096 limit must fail with OutOfCapacity.
    presentDesc.extent = {8192u, 256u, 1u};
    if (metal::ValidateTextureDescForMetal(state, presentDesc, true) != ErrorCode::OutOfCapacity) {
        return 53;
    }

    // 5b. Surface state & swapchain image epoch validation.
    if (!rhi::CanPresentOnSurface(rhi::SurfaceState::Active, {1170u, 2532u}, {1170u, 2532u}) ||
        rhi::CanPresentOnSurface(rhi::SurfaceState::Active, {1170u, 2532u}, {1284u, 2778u}) ||
        rhi::CanPresentOnSurface(rhi::SurfaceState::Minimized, {0u, 0u}, {1170u, 2532u}) ||
        rhi::CanPresentOnSurface(rhi::SurfaceState::Lost, {1170u, 2532u}, {1170u, 2532u})) {
        return 54;
    }

    // 5c. ReadPixels / MetalDevice::Readback contract:
    //     - Presentable (framebufferOnly = YES) swapchain textures MUST be rejected.
    //     - Async readback MUST be rejected.
    //     - Offscreen CopySrc RGBA8/BGRA8 textures succeed and Unpack preserves top-left RGBA8.
    if (metal::ValidateReadbackForMetal(state, rhi::Format::RGBA8Unorm,
                                        rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Present, 16u, 16u,
                                        16u * 16u * 4u, false) != ErrorCode::InvalidArgument) {
        return 55;
    }
    if (metal::ValidateReadbackForMetal(state, rhi::Format::RGBA8Unorm, rhi::TextureUsage::CopySrc, 16u, 16u,
                                        16u * 16u * 4u, true) != ErrorCode::UnsupportedPlatform) {
        return 56;
    }
    if (metal::ValidateReadbackForMetal(state, rhi::Format::BGRA8Unorm, rhi::TextureUsage::CopySrc, 16u, 16u,
                                        16u * 16u * 4u, false) != ErrorCode::Ok) {
        return 57;
    }

    // Verify 256-byte row-aligned BGRA8 -> top-left RGBA8 unpack.
    u8 rawRows[512]{};
    rawRows[0] = 10u;   // B
    rawRows[1] = 20u;   // G
    rawRows[2] = 30u;   // R
    rawRows[3] = 255u;  // A
    rawRows[256] = 40u; // row 1 B
    rawRows[257] = 50u; // row 1 G
    rawRows[258] = 60u; // row 1 R
    rawRows[259] = 128u;// row 1 A
    u8 unpacked[8]{};
    if (!metal::Unpack(Span<const u8>(rawRows, sizeof(rawRows)), Span<u8>(unpacked, sizeof(unpacked)), 1u, 2u,
                       rhi::Format::BGRA8Unorm) ||
        unpacked[0] != 30u || unpacked[1] != 20u || unpacked[2] != 10u || unpacked[3] != 255u ||
        unpacked[4] != 60u || unpacked[5] != 50u || unpacked[6] != 40u || unpacked[7] != 128u) {
        return 58;
    }

    // 5d. DeviceSession lifecycle: open -> submit -> complete -> loss -> rebuild -> stale rejection.
    metal::DeviceSession session{};
    if (!session.Open(probe, metal::EnginePolicy{}, 1u, 1u) || !session.active || session.lost ||
        session.deviceEpoch != 1u || session.generation != 1u) {
        return 59;
    }
    const u64 cacheRev1 = session.cacheRevision;
    const rhi::SubmissionToken tok1{1u, 1u};
    if (!session.RecordSubmission(tok1) || !session.ValidateSubmissionToken(1u, tok1)) {
        return 60;
    }
    if (session.EvaluateCallback(1u, 1u, 1u, false, 0) != metal::CallbackDisposition::Pending ||
        session.EvaluateCallback(1u, 1u, 1u, false, 1) != metal::CallbackDisposition::Ready ||
        !session.AdvanceCompleted(1u)) {
        return 61;
    }

    // Simulate GPU command buffer fault -> ConfirmLost path.
    session.MarkLost();
    if (session.active || !session.lost || session.caps.ready || session.caps.effectiveCaps.limits.isLiveHardwareReport ||
        session.ValidateCacheEntry(1u, cacheRev1) || session.ValidateSubmissionToken(1u, tok1)) {
        return 62;
    }

    // Rebuild into epoch 2, generation 2: stale epoch 1 callbacks MUST be ignored, never faulting epoch 2.
    if (!session.Open(probe, metal::EnginePolicy{}, 2u, 2u) || !session.active || session.lost ||
        session.deviceEpoch != 2u || session.generation != 2u) {
        return 63;
    }
    if (session.EvaluateCallback(1u, 1u, 1u, false, -1) != metal::CallbackDisposition::IgnoreStale ||
        session.EvaluateCallback(1u, 1u, 1u, true, 1) != metal::CallbackDisposition::IgnoreStale ||
        session.ValidateSubmissionToken(1u, tok1) || session.ValidateCacheEntry(1u, cacheRev1)) {
        return 64;
    }

    return 0;
}

} // namespace

#if defined(_MSC_VER)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    constexpr char shader[] = "engine/rendering/library/src/quad_metal.metal";
    constexpr char backend[] = "engine/rendering/library/src/metal.mm";
    PathChar shaderFile[kFileUnits + sizeof(shader)]{};
    PathChar backendFile[kFileUnits + sizeof(backend)]{};
    if (argc < 3 && (!SourcePath(shader, shaderFile) || !SourcePath(backend, backendFile))) {
        fprintf(stderr, "[FAIL] Unable to derive repository source paths from __FILE__\n");
        return 2;
    }
    const PathChar* shaderPath = argc >= 3 ? argv[1] : shaderFile;
    const PathChar* backendPath = argc >= 3 ? argv[2] : backendFile;

    HeapAllocator heap{};
    int rc = 0;

    rc = TestQuadMetalShaderContract(shaderPath, heap.Context());
    if (rc != 0) {
        return rc;
    }

    rc = TestMetalBackendSourceContract(backendPath, heap.Context());
    if (rc != 0) {
        return rc;
    }

    rc = TestVerticesNdcAndMetalShaderMath();
    if (rc != 0) {
        fprintf(stderr, "[FAIL] TestVerticesNdcAndMetalShaderMath failed with code %d\n", rc);
        return rc;
    }

    rc = TestMetalAdmissionAndPipelineContracts();
    if (rc != 0) {
        fprintf(stderr, "[FAIL] TestMetalAdmissionAndPipelineContracts failed with code %d\n", rc);
        return rc;
    }

    rc = TestSurfaceReadbackAndSessionContracts();
    if (rc != 0) {
        fprintf(stderr, "[FAIL] TestSurfaceReadbackAndSessionContracts failed with code %d\n", rc);
        return rc;
    }

#if defined(NOVA_GRAPHICS_METAL)
    rc = gd::TestCaptureCommands(heap.Context());
    if (rc != 0) {
        fprintf(stderr, "[FAIL] TestCaptureCommands failed with code %d\n", rc);
        return rc;
    }
    printf("NOVA_IOS_CAPTURE_COMMANDS PASS [HOST CONTRACT ONLY]\n");
#endif
    printf("NOVA_IOS_METAL_LIB_CONTRACT PASS "
           "[HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED: "
           "shader=quad_metal.metal(MSL2.4) backend=metal.mm(zero-STL) "
           "admission=iOS15+/Apple3..9 vertex=48B-NDC surface=BGRA8-framebufferOnly "
           "session=epoch-invalidation; macOS/Xcode27+iPhoneOS_arm64_NOT_EXECUTED]\n");
    return 0;
}
