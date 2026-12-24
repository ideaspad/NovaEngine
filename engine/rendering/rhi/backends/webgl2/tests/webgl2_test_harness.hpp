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

namespace harness_detail {

inline void SaturatingIncU64(uint64_t& value, bool* overflowed = nullptr) noexcept {
    if (value == UINT64_MAX) {
        if (overflowed != nullptr) {
            *overflowed = true;
        }
        return;
    }
    ++value;
}

inline void SaturatingAddU64(uint64_t& value, uint64_t delta, bool* overflowed = nullptr) noexcept {
    if (delta > UINT64_MAX - value) {
        value = UINT64_MAX;
        if (overflowed != nullptr) {
            *overflowed = true;
        }
        return;
    }
    value += delta;
}

inline void SaturatingSubU64(uint64_t& value, uint64_t delta, bool* underflowed = nullptr) noexcept {
    if (delta > value) {
        value = 0u;
        if (underflowed != nullptr) {
            *underflowed = true;
        }
        return;
    }
    value -= delta;
}

[[nodiscard]] inline const char* SafeText(const char* text, const char* fallback) noexcept {
    return (text != nullptr && text[0] != '\0') ? text : fallback;
}

} // namespace harness_detail

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;
    bool inCase = false;
    bool counterOverflow = false;

    ~TestContext() noexcept {
        fflush(stdout);
        fflush(stderr);
    }

    void BeginCase(const char* name) noexcept {
        if (inCase) {
            const char* previousCase = harness_detail::SafeText(currentCase, "<unnamed>");
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            harness_detail::SaturatingIncU64(cases, &counterOverflow);
            harness_detail::SaturatingIncU64(failedCases, &counterOverflow);
            printf("FAIL %s: BeginCase called before EndCase\n", previousCase);
            fflush(stdout);
        }
        currentCase = harness_detail::SafeText(name, "<unnamed>");
        caseChecks = 0;
        caseFailures = 0;
        inCase = true;
    }

    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        harness_detail::SaturatingIncU64(checks, &counterOverflow);
        harness_detail::SaturatingIncU64(caseChecks, &counterOverflow);
        if (!condition) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            printf("FAIL %s: %s (%s:%d)\n",
                   harness_detail::SafeText(currentCase, "<unnamed>"),
                   harness_detail::SafeText(expression, "<null-expr>"),
                   harness_detail::SafeText(file, "<unknown-file>"),
                   line);
            fflush(stdout);
        }
    }

    void ReportInvariantFailure(const char* message) noexcept {
        harness_detail::SaturatingIncU64(failures, &counterOverflow);
        if (inCase) {
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
        }
        printf("FAIL %s: %s\n",
               harness_detail::SafeText(currentCase, "<suite>"),
               harness_detail::SafeText(message, "<invariant-failure>"));
        fflush(stdout);
    }

    void EndCase() noexcept {
        const char* safeCase = harness_detail::SafeText(currentCase, "<unnamed>");
        if (!inCase) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            printf("FAIL %s: EndCase called without matching BeginCase\n", safeCase);
        }
        if (caseChecks == 0u) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            printf("FAIL %s: vacuous test case executed 0 checks\n", safeCase);
        }
        harness_detail::SaturatingIncU64(cases, &counterOverflow);
        const bool casePassed = (caseFailures == 0u && !counterOverflow);
        if (!casePassed) {
            harness_detail::SaturatingIncU64(failedCases, &counterOverflow);
        }
        printf("%s %s (%llu checks)\n", casePassed ? "PASS" : "FAIL", safeCase,
               static_cast<unsigned long long>(caseChecks));
        fflush(stdout);
        inCase = false;
        currentCase = "";
    }

    [[nodiscard]] bool Finalize() noexcept {
        if (inCase) {
            const char* safeCase = harness_detail::SafeText(currentCase, "<unnamed>");
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            harness_detail::SaturatingIncU64(cases, &counterOverflow);
            harness_detail::SaturatingIncU64(failedCases, &counterOverflow);
            printf("FAIL %s: unclosed test case (missing EndCase)\n", safeCase);
            inCase = false;
            currentCase = "";
        }
        if (cases == 0u) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            printf("FAIL <suite>: vacuous test suite executed 0 cases\n");
        }
        if (checks == 0u) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            printf("FAIL <suite>: vacuous test suite executed 0 checks\n");
        }
        if (counterOverflow) {
            if (failures == 0u) {
                failures = 1u;
            }
            printf("FAIL <suite>: test counter overflow detected\n");
        }
        fflush(stdout);
        return Passed();
    }

    [[nodiscard]] bool Passed() const noexcept {
        return cases > 0u && checks > 0u && failures == 0u && failedCases == 0u && !counterOverflow && !inCase;
    }
};

class TestAllocator final : public IAllocator {
public:
    TestAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~TestAllocator() override {
        if (HasLeaks() || HasCounterErrors()) {
            fprintf(stderr,
                    "LEAK TestAllocator(id=%llu): active_blocks=%llu active_bytes=%llu overflow=%d underflow=%d\n",
                    static_cast<unsigned long long>(m_instanceId),
                    static_cast<unsigned long long>(m_activeBlocks),
                    static_cast<unsigned long long>(m_activeBytes),
                    m_counterOverflow ? 1 : 0,
                    m_counterUnderflow ? 1 : 0);
            fflush(stderr);
        }
    }
    TestAllocator(const TestAllocator&) = delete;
    TestAllocator& operator=(const TestAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        harness_detail::SaturatingIncU64(m_attempts, &m_counterOverflow);
        if (!IsValidAlignment(alignment)) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        size_t total = 0;
        if (!CheckAddSize(sizeof(Header), effective - 1u, total) || !CheckAddSize(total, sizeBytes, total)) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(Header);
        const uintptr_t aligned = (start + (effective - 1u)) & ~(static_cast<uintptr_t>(effective) - 1u);
        Header header{};
        header.magic = kMagic;
        header.owner = m_instanceId;
        header.size = sizeBytes;
        header.alignment = alignment;
        header.base = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        harness_detail::SaturatingIncU64(m_activeBlocks, &m_counterOverflow);
        harness_detail::SaturatingAddU64(m_activeBytes, static_cast<uint64_t>(sizeBytes), &m_counterOverflow);
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (addr < sizeof(Header) || (addr & (static_cast<uintptr_t>(effective) - 1u)) != 0u) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        const uintptr_t headerAddr = addr - sizeof(Header);
        void* headerPtr = reinterpret_cast<void*>(headerAddr);
        Header header{};
        memcpy(&header, headerPtr, sizeof(Header));
        if (header.magic != kMagic) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        if (header.owner != m_instanceId) {
            harness_detail::SaturatingIncU64(m_crossContextDeallocations, &m_counterOverflow);
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(header.base);
        if (header.size != sizeBytes || header.alignment != alignment || header.base == nullptr ||
            baseAddr > headerAddr || (headerAddr - baseAddr) >= effective) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        static_assert(offsetof(Header, magic) == 0);
        volatile unsigned char* magicBytes = static_cast<volatile unsigned char*>(headerPtr);
        for (size_t i = 0; i < sizeof(header.magic); ++i) {
            magicBytes[i] = 0;
        }
        free(header.base);
        harness_detail::SaturatingIncU64(m_deallocations, &m_counterOverflow);
        harness_detail::SaturatingSubU64(m_activeBlocks, UINT64_C(1), &m_counterUnderflow);
        harness_detail::SaturatingSubU64(m_activeBytes, static_cast<uint64_t>(sizeBytes), &m_counterUnderflow);
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }
    [[nodiscard]] uint64_t Deallocations() const noexcept { return m_deallocations; }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }
    [[nodiscard]] uint64_t InvalidDeallocations() const noexcept { return m_invalidDeallocations; }
    [[nodiscard]] uint64_t CrossContextDeallocations() const noexcept { return m_crossContextDeallocations; }
    [[nodiscard]] bool HasLeaks() const noexcept { return m_activeBlocks != 0u || m_activeBytes != 0u; }
    [[nodiscard]] bool HasCounterErrors() const noexcept { return m_counterOverflow || m_counterUnderflow; }
    [[nodiscard]] bool IsClean() const noexcept { return !HasLeaks() && !HasCounterErrors(); }

    [[nodiscard]] bool VerifyNoLeaks(TestContext& context, const char* label = nullptr) const noexcept {
        if (IsClean()) {
            return true;
        }
        printf("FAIL %s: leak/accounting invariant violated for %s (id=%llu active_blocks=%llu "
               "active_bytes=%llu overflow=%d underflow=%d)\n",
               harness_detail::SafeText(context.currentCase, "<suite>"),
               harness_detail::SafeText(label, "TestAllocator"),
               static_cast<unsigned long long>(m_instanceId),
               static_cast<unsigned long long>(m_activeBlocks),
               static_cast<unsigned long long>(m_activeBytes),
               m_counterOverflow ? 1 : 0,
               m_counterUnderflow ? 1 : 0);
        context.ReportInvariantFailure("allocator leak or counter error detected");
        return false;
    }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static_assert(sizeof(Header) % alignof(Header) == 0);
    static_assert(offsetof(Header, magic) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x574542474C325445);

    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_failures = 0;
    uint64_t m_deallocations = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
    uint64_t m_invalidDeallocations = 0;
    uint64_t m_crossContextDeallocations = 0;
    bool m_counterOverflow = false;
    bool m_counterUnderflow = false;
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
    const size_t maxStart = haystack.Size() - needleLength;
    for (size_t i = 0; i <= maxStart; ++i) {
        if (memcmp(haystack.Data() + i, needle, needleLength) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline bool PixelMatches(const u8* rgba, size_t pixelIndex, u8 r, u8 g, u8 b, u8 a,
                                       int tolerance = 1) noexcept {
    if (rgba == nullptr || tolerance < 0 || pixelIndex > (SIZE_MAX / 4u)) {
        return false;
    }
    const u8* pixel = rgba + pixelIndex * 4u;
    const int dr = static_cast<int>(pixel[0]) - static_cast<int>(r);
    const int dg = static_cast<int>(pixel[1]) - static_cast<int>(g);
    const int db = static_cast<int>(pixel[2]) - static_cast<int>(b);
    const int da = static_cast<int>(pixel[3]) - static_cast<int>(a);
    const int absDr = dr < 0 ? -dr : dr;
    const int absDg = dg < 0 ? -dg : dg;
    const int absDb = db < 0 ? -db : db;
    const int absDa = da < 0 ? -da : da;
    return absDr <= tolerance && absDg <= tolerance && absDb <= tolerance && absDa <= tolerance;
}

inline void PrintPixel(const char* tag, const u8* rgba, size_t pixelIndex) noexcept {
    const char* safeTag = harness_detail::SafeText(tag, "<pixel>");
    if (rgba == nullptr || pixelIndex > (SIZE_MAX / 4u)) {
        printf("%s=(<null>)\n", safeTag);
        fflush(stdout);
        return;
    }
    const u8* pixel = rgba + pixelIndex * 4u;
    printf("%s=(%u,%u,%u,%u)\n", safeTag, static_cast<unsigned>(pixel[0]), static_cast<unsigned>(pixel[1]),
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
    desc.label = StringView(label != nullptr ? label : "");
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
    if (entries == nullptr && entryCount > 0u) {
        return Result<BindGroupLayoutHandle>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("webgl2_test_harness"),
                      StringView("null layout entries with non-zero count"), 0u});
    }
    BindGroupLayoutDesc desc;
    desc.label = StringView("layout");
    desc.group = group;
    desc.entries = Span<const BindingLayoutEntry>(entries, entryCount);
    return device.CreateBindGroupLayout(desc);
}

[[nodiscard]] inline Result<PipelineLayoutHandle> MakePipelineLayout(WebGL2Device& device,
                                                                     const BindGroupLayoutHandle* layouts,
                                                                     size_t layoutCount) noexcept {
    if (layouts == nullptr && layoutCount > 0u) {
        return Result<PipelineLayoutHandle>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("webgl2_test_harness"),
                      StringView("null pipeline layouts with non-zero count"), 0u});
    }
    PipelineLayoutDesc desc;
    desc.label = StringView("pipeline_layout");
    desc.layouts = Span<const BindGroupLayoutHandle>(layouts, layoutCount);
    return device.CreatePipelineLayout(desc);
}

[[nodiscard]] inline Result<BindGroupHandle> MakeBindGroup(WebGL2Device& device, BindGroupLayoutHandle layout,
                                                           const BindGroupEntry* entries,
                                                           size_t entryCount) noexcept {
    if (entries == nullptr && entryCount > 0u) {
        return Result<BindGroupHandle>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("webgl2_test_harness"),
                      StringView("null bind group entries with non-zero count"), 0u});
    }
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
    if (vertexSource == nullptr || fragmentSource == nullptr ||
        (buffers == nullptr && bufferCount > 0u) ||
        (attributes == nullptr && attributeCount > 0u) ||
        (colors == nullptr && colorCount > 0u)) {
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("webgl2_test_harness"),
                      StringView("null pipeline input pointer"), 0u});
    }
    ShaderModuleDesc vertexDesc = MakeShaderDesc(ShaderStage::Vertex, StringView(vertexSource));
    Result<ShaderModuleHandle> vertexShader = device.CreateShaderModule(vertexDesc);
    if (vertexShader.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(vertexShader.GetError());
    }
    ShaderModuleDesc fragmentDesc = MakeShaderDesc(ShaderStage::Fragment, StringView(fragmentSource));
    Result<ShaderModuleHandle> fragmentShader = device.CreateShaderModule(fragmentDesc);
    if (fragmentShader.IsErr()) {
        (void)device.DestroyShaderModule(vertexShader.Value());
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
    Result<RenderPipelineHandle> pipeline = device.CreateRenderPipeline(desc);
    if (pipeline.IsErr()) {
        (void)device.DestroyShaderModule(fragmentShader.Value());
        (void)device.DestroyShaderModule(vertexShader.Value());
    }
    return pipeline;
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
    do { \
        (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__); \
    } while (0)
