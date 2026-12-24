#include <stdio.h>

#include "ai_probe.hpp"

int main() {
    using namespace nova;
    using namespace nova::probe;

    Config devLocal{};
    devLocal.sessionId = 101u;
    devLocal.bundleDigest = 202u;
    devLocal.profile = BuildProfile::Development;
    devLocal.protocolVersion = 1u;
    devLocal.permissions = kAll;
    devLocal.local = true;

    const auto r1 = Negotiate(devLocal);
    if (r1 || r1.GetError().code != ErrorCode::UnsupportedPlatform) {
        fprintf(stderr, "FAIL: shipping gate accepted devLocal\n");
        return 1;
    }

    Config shippingRemote{};
    shippingRemote.sessionId = 101u;
    shippingRemote.bundleDigest = 202u;
    shippingRemote.profile = BuildProfile::Shipping;
    shippingRemote.protocolVersion = 1u;
    shippingRemote.permissions = kAll;
    shippingRemote.local = false;

    const auto r2 = Negotiate(shippingRemote);
    if (r2 || r2.GetError().code != ErrorCode::UnsupportedPlatform) {
        fprintf(stderr, "FAIL: shipping gate accepted shippingRemote\n");
        return 2;
    }

    printf("NOVA_AI_PROBE_SHIPPING_TESTS checks=2 failures=0 leaks=0\n");
    return 0;
}
