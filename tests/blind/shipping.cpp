#include "ai_probe.hpp"
#include <stdio.h>
#include <type_traits>

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#error "shipping.cpp must be compiled with NOVA_SHIPPING=1"
#endif

namespace {

template <typename T>
concept IsCompleteType = requires { sizeof(T); };

// Forward-declared WorldStateSource must remain incomplete (definition compiled out in Shipping).
static_assert(!IsCompleteType<nova::probe::WorldStateSource>);

// Public ABI constants and pure helpers remain available without dev probe runtime.
static_assert(nova::probe::kAll == 255u);
static_assert(nova::probe::kMaxBuildIdLength == 63u);
static_assert(!nova::probe::IsHardwareGpuSource(nova::probe::CaptureSource::None));
static_assert(!nova::probe::IsHardwareGpuSource(nova::probe::CaptureSource::SoftwareOffscreen));
static_assert(nova::probe::IsHardwareGpuSource(nova::probe::CaptureSource::GpuWebGL2));

// Shadow-ambiguity check: if any development-only symbol leaks into nova::probe under NOVA_SHIPPING=1,
// unqualified lookup below becomes ambiguous and fails compilation.
namespace shipping_fallback {
struct LocalProbe {};
struct ObservedValueKind {};
struct ObservedField {};
struct ObservedEntity {};
struct RuntimeStatsSnapshot {};
struct WorldSnapshotView {};
} // namespace shipping_fallback

namespace shipping_exclusion_check {
using namespace shipping_fallback;
using namespace nova::probe;
static_assert(std::is_same_v<LocalProbe, shipping_fallback::LocalProbe>);
static_assert(std::is_same_v<ObservedValueKind, shipping_fallback::ObservedValueKind>);
static_assert(std::is_same_v<ObservedField, shipping_fallback::ObservedField>);
static_assert(std::is_same_v<ObservedEntity, shipping_fallback::ObservedEntity>);
static_assert(std::is_same_v<RuntimeStatsSnapshot, shipping_fallback::RuntimeStatsSnapshot>);
static_assert(std::is_same_v<WorldSnapshotView, shipping_fallback::WorldSnapshotView>);
} // namespace shipping_exclusion_check

[[nodiscard]] bool IsRejectedAsUnsupported(const nova::probe::Config& cfg) noexcept {
    const nova::Result<void> res = nova::probe::Negotiate(cfg);
    return !res.IsOk() && res.GetError().code == nova::ErrorCode::UnsupportedPlatform;
}

} // namespace

int main() {
    nova::HeapAllocator heap;

    nova::probe::Config devLocal{};
    devLocal.sessionId = 1;
    devLocal.bundleDigest = 1;
    devLocal.profile = nova::probe::BuildProfile::Development;
    devLocal.protocolVersion = 1;
    devLocal.local = true;
    devLocal.buildId = nova::StringView("dev-build");

    nova::probe::Config shippingCfg = devLocal;
    shippingCfg.profile = nova::probe::BuildProfile::Shipping;

    nova::probe::Config remoteCfg = devLocal;
    remoteCfg.local = false;

    // Shipping must short-circuit with UnsupportedPlatform even for bad version/identity/buildId.
    nova::probe::Config badVersion = devLocal;
    badVersion.protocolVersion = 99;

    nova::probe::Config missingIdentity{};
    missingIdentity.profile = nova::probe::BuildProfile::Development;
    missingIdentity.local = true;

    nova::probe::Config badBuildId = devLocal;
    badBuildId.buildId = nova::StringView("bad\nbuild");

    if (nova::probe::CaptureSourceName(nova::probe::CaptureSource::None) != nova::StringView("none") ||
        nova::probe::CaptureSourceName(nova::probe::CaptureSource::GpuVulkan) != nova::StringView("gpu_vulkan")) {
        return 1;
    }

    if (!IsRejectedAsUnsupported({1, 1}) || !IsRejectedAsUnsupported(devLocal) ||
        !IsRejectedAsUnsupported(shippingCfg) || !IsRejectedAsUnsupported(remoteCfg) ||
        !IsRejectedAsUnsupported(badVersion) || !IsRejectedAsUnsupported(missingIdentity) ||
        !IsRejectedAsUnsupported(badBuildId)) {
        return 1;
    }

    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        return 2;
    }
    if (puts("SHIPPING disabled") == EOF) {
        return 3;
    }
    return 0;
}
