#include "ai_probe.hpp"
#include <stdio.h>

int main() {
    using namespace nova;
    using namespace nova::probe;

    // Even a valid local Development config MUST be rejected when NOVA_SHIPPING=1.
    Config devLocal{101, 202, BuildProfile::Development, 1, kAll, true};
    auto r1 = Negotiate(devLocal);
    if (r1 || r1.GetError().code != ErrorCode::UnsupportedPlatform) {
        fprintf(stderr, "shipping gate failed for devLocal\n");
        return 1;
    }

    Config shippingRemote{101, 202, BuildProfile::Shipping, 1, kAll, false};
    auto r2 = Negotiate(shippingRemote);
    if (r2 || r2.GetError().code != ErrorCode::UnsupportedPlatform) {
        fprintf(stderr, "shipping gate failed for shippingRemote\n");
        return 2;
    }

    Config badProto{0, 0, BuildProfile::Development, 99, 0, true};
    auto r3 = Negotiate(badProto);
    if (r3 || r3.GetError().code != ErrorCode::UnsupportedPlatform) {
        fprintf(stderr, "shipping gate failed for badProto\n");
        return 3;
    }

    puts("SHIPPING_GATE ok checks=3 leaks=0");
    return 0;
}
