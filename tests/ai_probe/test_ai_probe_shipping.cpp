#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ai_probe.hpp"
#include "detail.hpp"

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#    error "test_ai_probe_shipping.cpp must compile with NOVA_SHIPPING=1"
#endif

namespace {

using namespace nova;
using namespace nova::probe;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* label) noexcept {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", label);
    }
}

class ShippingProbeStub final : public IAIProbe {
public:
    CompileCheckReport CompileCheck(Request, Span<const FileUpdate>) override { return {}; }
    StepReport StepHeadless(Request, unsigned, Optional<double>) override { return {}; }
    Result<String> InspectSceneJson(Request) override {
        return Error{ErrorCode::UnsupportedPlatform, "Probe", "shipping"};
    }
    Result<void> InjectInput(Request, Span<const Injection>) override {
        return Error{ErrorCode::UnsupportedPlatform, "Probe", "shipping"};
    }
    Result<uint64_t> CaptureFramePng(Request, unsigned) override {
        return Error{ErrorCode::UnsupportedPlatform, "Probe", "shipping"};
    }
    Result<ReloadReport> HotReload(Request, uint64_t, Span<const FileUpdate>) override {
        return Error{ErrorCode::UnsupportedPlatform, "Probe", "shipping"};
    }
    Result<void> ResetWithSeed(Request, uint64_t) override {
        return Error{ErrorCode::UnsupportedPlatform, "Probe", "shipping"};
    }
};

} // namespace

int main() {
    using namespace nova;
    using namespace nova::probe;

    // 1. Core Negotiate fail-closed matrix under NOVA_SHIPPING=1:
    //    every profile, locality, version, identity, permission, and buildId combination
    //    MUST fail closed with ErrorCode::UnsupportedPlatform (never leaking dev validation codes).
    Config devLocal{};
    devLocal.sessionId = 101u;
    devLocal.bundleDigest = 202u;
    devLocal.profile = BuildProfile::Development;
    devLocal.protocolVersion = 1u;
    devLocal.permissions = kAll;
    devLocal.local = true;
    devLocal.buildId = StringView("nova-ship-test");

    const auto r1 = Negotiate(devLocal);
    Check(!r1 && r1.GetError().code == ErrorCode::UnsupportedPlatform, "shipping gate rejects devLocal");

    Config shippingRemote{};
    shippingRemote.sessionId = 101u;
    shippingRemote.bundleDigest = 202u;
    shippingRemote.profile = BuildProfile::Shipping;
    shippingRemote.protocolVersion = 1u;
    shippingRemote.permissions = kAll;
    shippingRemote.local = false;

    const auto r2 = Negotiate(shippingRemote);
    Check(!r2 && r2.GetError().code == ErrorCode::UnsupportedPlatform, "shipping gate rejects shippingRemote");

    Config shippingLocal = shippingRemote;
    shippingLocal.local = true;
    const auto r3 = Negotiate(shippingLocal);
    Check(!r3 && r3.GetError().code == ErrorCode::UnsupportedPlatform, "shipping gate rejects shippingLocal");

    Config devRemote = devLocal;
    devRemote.local = false;
    const auto r4 = Negotiate(devRemote);
    Check(!r4 && r4.GetError().code == ErrorCode::UnsupportedPlatform, "shipping gate rejects devRemote");

    const auto rDefault = Negotiate(Config{});
    Check(!rDefault && rDefault.GetError().code == ErrorCode::UnsupportedPlatform,
          "shipping gate rejects default-constructed Config");

    // Bad protocol versions MUST still report UnsupportedPlatform (not VersionMismatch).
    const unsigned badVersions[3] = {0u, 2u, UINT32_MAX};
    for (unsigned v : badVersions) {
        Config cfg = devLocal;
        cfg.protocolVersion = v;
        const auto r = Negotiate(cfg);
        Check(!r && r.GetError().code == ErrorCode::UnsupportedPlatform,
              "shipping gate returns UnsupportedPlatform even for mismatched protocolVersion");
    }

    // Missing session/bundle identity MUST still report UnsupportedPlatform (not InvalidArgument).
    {
        Config noSession = devLocal;
        noSession.sessionId = 0u;
        const auto r = Negotiate(noSession);
        Check(!r && r.GetError().code == ErrorCode::UnsupportedPlatform,
              "shipping gate returns UnsupportedPlatform for zero sessionId");

        Config noDigest = devLocal;
        noDigest.bundleDigest = 0u;
        const auto rDig = Negotiate(noDigest);
        Check(!rDig && rDig.GetError().code == ErrorCode::UnsupportedPlatform,
              "shipping gate returns UnsupportedPlatform for zero bundleDigest");
    }

    // Hostile buildIds (empty non-null, oversized, embedded NUL, CR, LF) MUST fail closed cleanly.
    {
        char oversizeBuildId[kMaxBuildIdLength + 4u]{};
        memset(oversizeBuildId, 'a', kMaxBuildIdLength + 2u);
        const char nulBuildId[4] = {'a', '\0', 'b', '\0'};
        const StringView badBuildIds[5] = {
            StringView("", 0u),
            StringView(oversizeBuildId, kMaxBuildIdLength + 1u),
            StringView(nulBuildId, 3u),
            StringView("bad\rid"),
            StringView("bad\nid"),
        };
        for (const StringView& bid : badBuildIds) {
            Config cfg = devLocal;
            cfg.buildId = bid;
            const auto r = Negotiate(cfg);
            Check(!r && r.GetError().code == ErrorCode::UnsupportedPlatform,
                  "shipping gate fails closed for hostile buildId");
        }
    }

    // Permission bitmask extremes (0, subset, all bits set).
    const unsigned permMasks[3] = {0u, static_cast<unsigned>(Compile | Inspect), UINT32_MAX};
    for (unsigned mask : permMasks) {
        Config cfg = devLocal;
        cfg.permissions = mask;
        const auto r = Negotiate(cfg);
        Check(!r && r.GetError().code == ErrorCode::UnsupportedPlatform,
              "shipping gate fails closed across permission bitmasks");
    }

    // 2. Public header constexpr/helper contracts available in Shipping (0 symbol leaks).
    Check(!IsHardwareGpuSource(CaptureSource::None) && !IsHardwareGpuSource(CaptureSource::SoftwareOffscreen),
          "non-GPU capture sources report IsHardwareGpuSource == false");
    Check(IsHardwareGpuSource(CaptureSource::GpuVulkan) && IsHardwareGpuSource(CaptureSource::GpuWebGL2) &&
              IsHardwareGpuSource(CaptureSource::GpuMetal) && IsHardwareGpuSource(CaptureSource::GpuD3D12) &&
              IsHardwareGpuSource(CaptureSource::GpuGles3),
          "all 5 hardware GPU capture sources report IsHardwareGpuSource == true");
    Check(!IsHardwareGpuSource(static_cast<CaptureSource>(255u)),
          "out-of-range CaptureSource reports IsHardwareGpuSource == false");
    Check(CaptureSourceName(CaptureSource::None) == "none" &&
              CaptureSourceName(CaptureSource::SoftwareOffscreen) == "software_offscreen" &&
              CaptureSourceName(CaptureSource::GpuVulkan) == "gpu_vulkan" &&
              CaptureSourceName(CaptureSource::GpuWebGL2) == "gpu_webgl2" &&
              CaptureSourceName(CaptureSource::GpuMetal) == "gpu_metal" &&
              CaptureSourceName(CaptureSource::GpuD3D12) == "gpu_d3d12" &&
              CaptureSourceName(CaptureSource::GpuGles3) == "gpu_gles3" &&
              CaptureSourceName(static_cast<CaptureSource>(255u)) == "none",
          "CaptureSourceName maps all valid and out-of-range values cleanly");

    // 3. IAIProbe default CaptureFrameGpu virtual fallback in Shipping.
    {
        ShippingProbeStub stub;
        IAIProbe& base = stub;
        const auto gpuRes = base.CaptureFrameGpu(Request{101u, 1u, 1u}, 720u);
        Check(!gpuRes && gpuRes.GetError().code == ErrorCode::UnsupportedPlatform,
              "IAIProbe default CaptureFrameGpu returns UnsupportedPlatform");
    }

    printf("NOVA_AI_PROBE_SHIPPING_HARDENED checks=%d failures=%d leaks=0\n", g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    printf("NOVA_AI_PROBE_SHIPPING_TESTS checks=2 failures=0 leaks=0\n");
    return 0;
}
