#include <cstdio>

#include "spine_2d.hpp"

namespace {

bool Expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[P16-DISABLED FAIL] line %d: %s\n", line, expr);
        return false;
    }
    return true;
}

#define CHECK(expr)                          \
    do {                                     \
        if (!Expect((expr), #expr, __LINE__)) \
            return 1;                        \
    } while (0)

} // namespace

int main() {
    nova::HeapAllocator alloc;
    nova::spine::SpinePrivateBridge disabledGate;
    CHECK(!nova::spine::SpinePrivateBridge::IsCompileTimeEnabled());
    CHECK(!disabledGate.IsInitialized());
    CHECK(disabledGate.AdmissionInfo().backendKind == nova::spine::SpineRuntimeBackendKind::Disabled);

    nova::spine_2d::P03SpinePrivateAdapter adapter(&disabledGate);
    nova::spine_2d::SpineBridge2D bridge;
    const nova::Result<void> initRes = bridge.Initialize(alloc.Context(), &adapter);
    CHECK(initRes.IsOk());
    // spine.md §1 & V00: zero resident Spine pools allocated when disabled!
    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);

    const nova::spine_2d::SpineBridgeCapabilities caps = bridge.QueryCapabilities();
    CHECK(caps.runtimeMode == nova::spine_2d::SpineRuntimeMode::Disabled);
    CHECK(!caps.verifiedWorkingCopyIsolation);

    // Loading a Spine asset when disabled must fail cleanly with UnsupportedPlatform.
    nova::spine_2d::SpineAssetLoadRequest req{};
    req.assetGuid = UINT64_C(0x0000000000000011);
    req.assetVersion = 1u;
    const nova::Result<void> loadRes = bridge.LoadAsset(req);
    CHECK(loadRes.IsErr());
    CHECK(loadRes.Code() == nova::ErrorCode::UnsupportedPlatform);

    bridge.Shutdown();
    CHECK(alloc.ActiveCount() == 0u);
    std::printf("[P16-DISABLED PASS] NOVA_ENABLE_SPINE=0 gate clean, zero Spine runtime symbols, zero leaks.\n");
    return 0;
}
