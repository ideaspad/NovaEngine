// Verifies that P01 contract headers coexist cleanly with Nova Foundation,
// Scene (entity.hpp), and Asset (asset_manager.hpp) with zero ODR/name collisions,
// and that ContractError wire values match nova::ErrorCode 1-to-1.

#include <foundation.hpp>
#include <world/entity.hpp>
#include <asset_manager.hpp>

#include "contract/contract.hpp"

namespace p01_interop_check {

namespace c = nova::presentation::contract;

// 1-to-1 wire alignment between ContractError and nova::ErrorCode.
#define P01_CHECK_ERR(name)                                                                         \
    static_assert(static_cast<uint16_t>(c::ContractError::name) ==                                  \
                      static_cast<uint16_t>(nova::ErrorCode::name),                                 \
                  "ContractError::" #name " must match nova::ErrorCode::" #name)

P01_CHECK_ERR(Ok);
P01_CHECK_ERR(InvalidArgument);
P01_CHECK_ERR(NotFound);
P01_CHECK_ERR(AlreadyExists);
P01_CHECK_ERR(OutOfCapacity);
P01_CHECK_ERR(CyclicDependency);
P01_CHECK_ERR(MissingDependency);
P01_CHECK_ERR(InvalidHandle);
P01_CHECK_ERR(InvalidState);
P01_CHECK_ERR(VersionMismatch);
P01_CHECK_ERR(CompileFailed);
P01_CHECK_ERR(IOError);
P01_CHECK_ERR(UnsupportedPlatform);
P01_CHECK_ERR(DeviceLost);
P01_CHECK_ERR(SurfaceLost);
P01_CHECK_ERR(InternalError);
P01_CHECK_ERR(Canceled);
P01_CHECK_ERR(QuotaExceeded);
P01_CHECK_ERR(IncompatibleContent);
P01_CHECK_ERR(OutOfMemory);
P01_CHECK_ERR(SizeOverflow);
P01_CHECK_ERR(InvalidAlignment);
P01_CHECK_ERR(CrossContext);
P01_CHECK_ERR(DuplicateKey);
P01_CHECK_ERR(InvalidEncoding);
P01_CHECK_ERR(Overflow);
P01_CHECK_ERR(SingularMatrix);
P01_CHECK_ERR(StaleLease);
P01_CHECK_ERR(BufferTooSmall);

#undef P01_CHECK_ERR

// Mix64 v1 bit-exact match with engine/foundation/hash/hash.hpp.
static_assert(c::Mix64(0u) == nova::Mix64(0u));
static_assert(c::Mix64(UINT64_C(0x50544631)) == nova::Mix64(UINT64_C(0x50544631)));
static_assert(c::Mix64(UINT64_C(0x0020000000000002)) == nova::Mix64(UINT64_C(0x0020000000000002)));

// WorldKey and EntityHandle packing bit-exact match with engine/scene/world/entity.hpp.
static_assert(c::WorldKey::Pack(7u, 42u).raw == nova::PackWorld(7u, 42u));
static_assert(c::EntityHandle::Pack(13u, 5u, 1u).raw == nova::EntityHandle::Pack(13u, 5u, 1u).raw);

int VerifyFoundationInterop() noexcept {
    // Runtime check that Fnv1a64 matches foundation/hash/hash.hpp.
    const char sample[] = "NPAC-closure-v1";
    const uint64_t a = c::Fnv1a64(sample, sizeof(sample) - 1u);
    const uint64_t b = nova::Fnv1a64(sample, sizeof(sample) - 1u);
    return a == b ? 1 : 0;
}

} // namespace p01_interop_check
