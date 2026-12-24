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
static_assert(c::kFnvOffsetBasis64 == nova::kFnvOffsetBasis64);
static_assert(c::kFnvPrime64 == nova::kFnvPrime64);
static_assert(c::Mix64(0u) == nova::Mix64(0u));
static_assert(c::Mix64(1u) == nova::Mix64(1u));
static_assert(c::Mix64(UINT64_MAX) == nova::Mix64(UINT64_MAX));
static_assert(c::Mix64(UINT64_C(0x8000000000000000)) == nova::Mix64(UINT64_C(0x8000000000000000)));
static_assert(c::Mix64(c::kPrefabUuidSeedHigh) == nova::Mix64(c::kPrefabUuidSeedHigh));
static_assert(c::Mix64(c::kPrefabUuidSeedLow) == nova::Mix64(c::kPrefabUuidSeedLow));
static_assert(c::Mix64(UINT64_C(0x0020000000000002)) == nova::Mix64(UINT64_C(0x0020000000000002)));

// WorldKey, EntityHandle, EntityRef & EntityUUID layout and packing parity with engine/scene/world/entity.hpp.
static_assert(c::kMaxWorldGeneration == nova::kMaxWorldGeneration);
static_assert(sizeof(c::WorldKey) == sizeof(nova::WorldKey));
static_assert(c::WorldKey::Pack(0u, 1u).raw == nova::PackWorld(0u, 1u));
static_assert(c::WorldKey::Pack(1u, 0u).raw == nova::PackWorld(1u, 0u));
static_assert(c::WorldKey::Pack(1u, c::kMaxWorldGeneration + 1u).raw ==
              nova::PackWorld(1u, nova::kMaxWorldGeneration + 1u));
static_assert(c::WorldKey::Pack(7u, 42u).raw == nova::PackWorld(7u, 42u));
static_assert(c::WorldKey::Pack(0xFFFFu, c::kMaxWorldGeneration).raw ==
              nova::PackWorld(0xFFFFu, nova::kMaxWorldGeneration));

static_assert(sizeof(c::EntityHandle) == sizeof(nova::EntityHandle));
static_assert(c::EntityHandle::kMaxGeneration == nova::EntityHandle::kMaxGeneration);
static_assert(c::EntityHandle::kMaxIndex == nova::EntityHandle::kMaxIndex);
static_assert(c::EntityHandle::Pack(0u, 0u, 1u).raw == nova::EntityHandle::Pack(0u, 0u, 1u).raw);
static_assert(c::EntityHandle::Pack(0u, 1u, 0u).raw == nova::EntityHandle::Pack(0u, 1u, 0u).raw);
static_assert(c::EntityHandle::Pack(0u, c::EntityHandle::kMaxGeneration + 1u, 1u).raw ==
              nova::EntityHandle::Pack(0u, nova::EntityHandle::kMaxGeneration + 1u, 1u).raw);
static_assert(c::EntityHandle::Pack(13u, 5u, 1u).raw == nova::EntityHandle::Pack(13u, 5u, 1u).raw);
static_assert(c::EntityHandle::Pack(UINT32_MAX, c::EntityHandle::kMaxGeneration, 0xFFu).raw ==
              nova::EntityHandle::Pack(UINT32_MAX, nova::EntityHandle::kMaxGeneration, 0xFFu).raw);

static_assert(sizeof(c::EntityRef) == sizeof(nova::EntityRef));
static_assert(alignof(c::EntityRef) == alignof(nova::EntityRef));
static_assert(offsetof(c::EntityRef, world) == offsetof(nova::EntityRef, world));
static_assert(offsetof(c::EntityRef, local) == offsetof(nova::EntityRef, local));

static_assert(sizeof(c::EntityUUID) == sizeof(nova::EntityUUID));
static_assert(alignof(c::EntityUUID) == alignof(nova::EntityUUID));
static_assert(offsetof(c::EntityUUID, high) == offsetof(nova::EntityUUID, high));
static_assert(offsetof(c::EntityUUID, low) == offsetof(nova::EntityUUID, low));

int VerifyFoundationInterop() noexcept {
    // Runtime Fnv1a64 parity across empty, null, ASCII, and embedded-NUL binary inputs.
    if (c::Fnv1a64(nullptr, 0u) != nova::Fnv1a64(nullptr, 0u)) return 0;
    if (c::Fnv1a64(nullptr, 8u) != nova::Fnv1a64(nullptr, 8u)) return 0;
    const char sample[] = "NPAC-closure-v1";
    if (c::Fnv1a64(sample, sizeof(sample) - 1u) != nova::Fnv1a64(sample, sizeof(sample) - 1u)) return 0;
    const uint8_t binSample[8] = {0x00u, 0xFFu, 0x01u, 0x00u, 0x7Fu, 0x80u, 0x55u, 0xAAu};
    if (c::Fnv1a64(binSample, sizeof(binSample)) != nova::Fnv1a64(binSample, sizeof(binSample))) return 0;

    // Runtime EntityUUID validity and strict ordering parity with nova::EntityUUID.
    const c::EntityUUID cu0{0u, 0u};
    const nova::EntityUUID nu0{0u, 0u};
    if (cu0.IsValid() != nu0.Valid()) return 0;

    const c::EntityUUID cu1{0u, 9u};
    const c::EntityUUID cu2{1u, 0u};
    const nova::EntityUUID nu1{0u, 9u};
    const nova::EntityUUID nu2{1u, 0u};
    if (cu1.IsValid() != nu1.Valid() || cu2.IsValid() != nu2.Valid()) return 0;
    if (cu1.Before(cu2) != nu1.Before(nu2) || cu2.Before(cu1) != nu2.Before(nu1)) return 0;
    if (cu1.Before(cu1) != nu1.Before(nu1)) return 0;

    // Runtime full 0..28 ErrorCode <-> ContractError round-trip parity.
    for (uint16_t raw = 0u; raw <= static_cast<uint16_t>(c::ContractError::BufferTooSmall); ++raw) {
        const auto ce = static_cast<c::ContractError>(raw);
        const auto ne = static_cast<nova::ErrorCode>(raw);
        if (static_cast<uint16_t>(ce) != static_cast<uint16_t>(ne)) return 0;
    }

    // Runtime Mix64 parity across representative bit patterns.
    const uint64_t seeds[6] = {
        0u, 1u, UINT64_C(0x9E3779B97F4A7C15), UINT64_C(0x0020000000000001),
        UINT64_C(0xFFFFFFFF00000000), UINT64_MAX};
    for (size_t i = 0u; i < 6u; ++i) {
        if (c::Mix64(seeds[i]) != nova::Mix64(seeds[i])) return 0;
    }

    return 1;
}

} // namespace p01_interop_check
