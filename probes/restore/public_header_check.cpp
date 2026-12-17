#include "restore_bridge.hpp"
#include "restore_envelope.hpp"

// Standalone public header verification TU:
// Must compile cleanly with -fno-exceptions -fno-rtti and ZERO daScript or STL includes.
static_assert(sizeof(nova::restore_probe::HostState) == 48);
static_assert(alignof(nova::restore_probe::HostState) == 8);
static_assert(sizeof(nova::restore_probe::EnvelopeHeader) == 64);
static_assert(nova::restore_probe::ValidateHostStateLayout(nova::restore_probe::ExpectedHostStateLayout()) == 0);

int nova_restore_public_header_check_anchor() noexcept {
    return static_cast<int>(nova::restore_probe::kEnvelopeVersion);
}
