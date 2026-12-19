// Standalone public-header compilation purity test (ADR-0012, docs/third-party.md §4).
// Must compile cleanly with ZERO vendor include paths and ZERO STL containers.

#include "spine_bridge_types.hpp"
#include "spine_config.hpp"
#include "spine_private_bridge.hpp"
#include "spn1_format.hpp"

#include <stdio.h>

int main() {
    const nova::spine::SpineAdmissionInfo info = nova::spine::QuerySpineAdmissionInfo();
    static_assert(sizeof(nova::spine::SpineVertex20B) == 20u);
    static_assert(sizeof(nova::spine::SpineDarkColor4B) == 4u);
    if (info.lockedExportMajor != 4u || info.lockedExportMinor != 2u) {
        fprintf(stderr, "FAIL: unexpected locked Spine export version %u.%u\n", info.lockedExportMajor,
                info.lockedExportMinor);
        return 1;
    }
    printf("PASS: p03_header_purity_test (enabled=%d, vendorAdmitted=%d)\n", info.compileTimeEnabled ? 1 : 0,
           info.officialVendorAdmitted ? 1 : 0);
    return 0;
}
