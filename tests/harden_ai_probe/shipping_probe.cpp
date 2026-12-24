#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#error "shipping_probe.cpp must be compiled with -DNOVA_SHIPPING=1"
#endif

#include "ai_probe.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

namespace {

using namespace nova;
using namespace nova::probe;

// Compile-time ABI, bounds, and Shipping-safe value-type contract guards.
static_assert(kAll == 255u, "Unexpected probe capability mask");
static_assert(kMaxTicksPerRequest == 600u, "Unexpected kMaxTicksPerRequest");
static_assert(kMaxFiles == 4u, "Unexpected kMaxFiles");
static_assert(kMaxBytes == 4096u, "Unexpected kMaxBytes");
static_assert(kDefaultCaptureWidth == 720u, "Unexpected kDefaultCaptureWidth");
static_assert(kMaxCaptureDimension == 4096u, "Unexpected kMaxCaptureDimension");
static_assert(kMaxReadbackPolls == 120u, "Unexpected kMaxReadbackPolls");
static_assert(kMaxQueuedInputs == 64u, "Unexpected kMaxQueuedInputs");
static_assert(kMaxBuildIdLength == 63u, "Unexpected kMaxBuildIdLength");

static_assert(sizeof(Session::buildId) == kMaxBuildIdLength + 1u, "Session::buildId ABI mismatch");
static_assert(sizeof(Diagnostic::file) == 128u && sizeof(Diagnostic::message) == 384u, "Diagnostic ABI mismatch");
static_assert(sizeof(FrozenElement::id) == 64u && sizeof(FrozenElement::tag) == 32u &&
                  sizeof(FrozenElement::text) == 128u,
              "FrozenElement ABI mismatch");

static_assert(std::is_trivially_copyable_v<Request>, "Request must be trivially copyable");
static_assert(std::is_trivially_copyable_v<Injection>, "Injection must be trivially copyable");
static_assert(std::is_trivially_copyable_v<ViewState>, "ViewState must be trivially copyable");
static_assert(std::is_trivially_copyable_v<CaptureMetrics>, "CaptureMetrics must be trivially copyable");
static_assert(std::is_trivially_copyable_v<ObservationStats>, "ObservationStats must be trivially copyable");

static_assert(static_cast<uint8_t>(CaptureSource::None) == 0u);
static_assert(static_cast<uint8_t>(CaptureSource::SoftwareOffscreen) == 1u);
static_assert(!IsHardwareGpuSource(CaptureSource::None));
static_assert(!IsHardwareGpuSource(CaptureSource::SoftwareOffscreen));
static_assert(IsHardwareGpuSource(CaptureSource::GpuVulkan));
static_assert(IsHardwareGpuSource(CaptureSource::GpuWebGL2));
static_assert(IsHardwareGpuSource(CaptureSource::GpuMetal));
static_assert(IsHardwareGpuSource(CaptureSource::GpuD3D12));
static_assert(IsHardwareGpuSource(CaptureSource::GpuGles3));

[[nodiscard]] bool VerifyRejectedInShipping(const Config& cfg, const char* label) noexcept {
    const Result<void> res = Negotiate(cfg);
    if (!res.IsErr()) {
        fprintf(stderr, "shipping gate unexpectedly accepted %s\n", label);
        return false;
    }
    const Error& err = res.GetError();
    if (err.code != ErrorCode::UnsupportedPlatform || err.sourceTag != StringView("Probe") || err.message.IsEmpty()) {
        fprintf(stderr, "shipping gate returned wrong error for %s (code=%u)\n", label, static_cast<unsigned>(err.code));
        return false;
    }
    return true;
}

[[nodiscard]] bool VerifyCaptureSourceBounds() noexcept {
    struct SourceNameCase {
        CaptureSource source;
        const char* expected;
    };
    static constexpr SourceNameCase kCases[] = {
        {CaptureSource::None, "none"},
        {CaptureSource::SoftwareOffscreen, "software_offscreen"},
        {CaptureSource::GpuVulkan, "gpu_vulkan"},
        {CaptureSource::GpuWebGL2, "gpu_webgl2"},
        {CaptureSource::GpuMetal, "gpu_metal"},
        {CaptureSource::GpuD3D12, "gpu_d3d12"},
        {CaptureSource::GpuGles3, "gpu_gles3"},
        {static_cast<CaptureSource>(255u), "none"},
    };
    constexpr size_t kCaseCount = sizeof(kCases) / sizeof(kCases[0]);
    for (size_t i = 0u; i < kCaseCount; ++i) {
        const StringView name = CaptureSourceName(kCases[i].source);
        if (name.Data() == nullptr || name != StringView(kCases[i].expected)) {
            fprintf(stderr, "CaptureSourceName mismatch at index %u\n", static_cast<unsigned>(i));
            return false;
        }
    }
    return true;
}

} // namespace

int main() {
    // 1. Core 3 Shipping gate checks: valid local Development, remote Shipping, and malformed protocol.
    Config devLocal{101u, 202u, BuildProfile::Development, 1u, kAll, true};
    if (!VerifyRejectedInShipping(devLocal, "devLocal")) {
        return 1;
    }

    Config shippingRemote{101u, 202u, BuildProfile::Shipping, 1u, kAll, false};
    if (!VerifyRejectedInShipping(shippingRemote, "shippingRemote")) {
        return 2;
    }

    Config badProto{0u, 0u, BuildProfile::Development, 99u, 0u, true};
    if (!VerifyRejectedInShipping(badProto, "badProto")) {
        return 3;
    }

    // 2. Extended ABI/bounds/null/buildId/capability matrix under NOVA_SHIPPING=1.
    char maxBuildId[kMaxBuildIdLength + 1u]{};
    memset(maxBuildId, 'b', kMaxBuildIdLength);
    char oversizedBuildId[kMaxBuildIdLength + 2u]{};
    memset(oversizedBuildId, 'x', kMaxBuildIdLength + 1u);
    static constexpr char kEmbeddedNulBuildId[] = {'n', 'v', '\0', '1'};

    Config matrix[10]{};
    // Default null/zero config.
    matrix[0] = Config{};
    // Local Shipping profile.
    matrix[1] = Config{1u, 2u, BuildProfile::Shipping, 1u, kAll, true};
    // Remote Development profile.
    matrix[2] = Config{1u, 2u, BuildProfile::Development, 1u, kAll, false};
    // Max valid buildId length (63 bytes).
    matrix[3] = devLocal;
    matrix[3].buildId = StringView(maxBuildId, kMaxBuildIdLength);
    // Oversized buildId length (64 bytes).
    matrix[4] = devLocal;
    matrix[4].buildId = StringView(oversizedBuildId, kMaxBuildIdLength + 1u);
    // Empty non-null buildId.
    matrix[5] = devLocal;
    matrix[5].buildId = StringView("", 0u);
    // Embedded NUL buildId.
    matrix[6] = devLocal;
    matrix[6].buildId = StringView(kEmbeddedNulBuildId, sizeof(kEmbeddedNulBuildId));
    // CRLF injection buildId.
    matrix[7] = devLocal;
    matrix[7].buildId = StringView("build\r\ninject");
    // Boundary IDs & high permission bits.
    matrix[8] = Config{UINT64_MAX, UINT64_MAX, BuildProfile::Development, UINT32_MAX, 0xFFFFFFFFu, true};
    // Single-capability mask with null providers.
    matrix[9] = Config{7u, 9u, BuildProfile::Development, 1u, static_cast<unsigned>(Capability::Dom), true};

    for (size_t i = 0u; i < sizeof(matrix) / sizeof(matrix[0]); ++i) {
        if (!VerifyRejectedInShipping(matrix[i], "matrix")) {
            return 4;
        }
    }

    if (!VerifyCaptureSourceBounds()) {
        return 5;
    }

    // 3. Verify Foundation HeapAllocator stays completely leak-free in Shipping gate binary.
    HeapAllocator heap;
    {
        String tag(heap.Context());
        if (!tag.TryAssign(StringView("shipping_gate")) || tag.View() != StringView("shipping_gate")) {
            fprintf(stderr, "shipping allocator sanity check failed\n");
            return 6;
        }
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.CrossContextDeallocationCount() != 0u ||
        heap.InvalidDeallocationCount() != 0u || heap.TotalAllocationCount() != heap.TotalDeallocationCount()) {
        fprintf(stderr, "shipping gate heap leak detected: active=%llu bytes=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 7;
    }

    if (puts("SHIPPING_GATE ok checks=3 leaks=0") == EOF || fflush(stdout) != 0) {
        return 8;
    }
    return 0;
}
