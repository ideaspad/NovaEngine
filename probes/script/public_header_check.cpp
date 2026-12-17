// Standalone compile check: MUST compile without any daScript include paths or STL containers.
#include "host_state.hpp"
#include "script_bridge.hpp"

namespace nova::script_probe {

static_assert(sizeof(HostState) == 48);
static_assert(alignof(HostState) == 8);

int32_t VerifyStandaloneHeaderContract() noexcept {
    HostStateLayout bad = ExpectedHostStateLayout();
    bad.fields[6].offset += 4u;
    if (ValidateHostStateLayout(bad) != kBadLayout) {
        return -1;
    }
    if (ValidateHostStateLayout(ExpectedHostStateLayout()) != kOk) {
        return -2;
    }
    return 0;
}

} // namespace nova::script_probe
