#pragma once

// P05 <-> P01 Contract Alignment Header.
// Provides lossless bidirectional conversion between nova::presentation::time and
// nova::presentation::contract frozen wire/protocol structs (engine/runtime_2d/presentation/contract/).
// Strictly STL-free (ADR-0012).

#include "../contract/commands.hpp"
#include "../contract/identity.hpp"
#include "../contract/tickets.hpp"
#include "presentation_scheduler.hpp"
#include "confirmation_queue.hpp"

namespace nova::presentation::time {

// ============================================================================
// Compile-Time Alignment Verification (P01 Frozen Constants & ErrorCode 1:1)
// ============================================================================

static_assert(kDefaultScriptFactsPerStep == contract::kMaxVfxOpsPerStep);
static_assert(kDefaultConfirmedBurstSteps == contract::kMaxConfirmQueueSteps);
static_assert(kDefaultConfirmedFactCapacity == contract::kDefaultConfirmQueueEvents);
static_assert(kDefaultCorrectionWindowTicks == contract::kDefaultCorrectionWindowTicks);

static_assert(static_cast<uint16_t>(ErrorCode::Ok) == static_cast<uint16_t>(contract::ContractError::Ok));
static_assert(static_cast<uint16_t>(ErrorCode::InvalidArgument) ==
              static_cast<uint16_t>(contract::ContractError::InvalidArgument));
static_assert(static_cast<uint16_t>(ErrorCode::NotFound) ==
              static_cast<uint16_t>(contract::ContractError::NotFound));
static_assert(static_cast<uint16_t>(ErrorCode::AlreadyExists) ==
              static_cast<uint16_t>(contract::ContractError::AlreadyExists));
static_assert(static_cast<uint16_t>(ErrorCode::OutOfCapacity) ==
              static_cast<uint16_t>(contract::ContractError::OutOfCapacity));
static_assert(static_cast<uint16_t>(ErrorCode::CyclicDependency) ==
              static_cast<uint16_t>(contract::ContractError::CyclicDependency));
static_assert(static_cast<uint16_t>(ErrorCode::MissingDependency) ==
              static_cast<uint16_t>(contract::ContractError::MissingDependency));
static_assert(static_cast<uint16_t>(ErrorCode::InvalidHandle) ==
              static_cast<uint16_t>(contract::ContractError::InvalidHandle));
static_assert(static_cast<uint16_t>(ErrorCode::InvalidState) ==
              static_cast<uint16_t>(contract::ContractError::InvalidState));
static_assert(static_cast<uint16_t>(ErrorCode::VersionMismatch) ==
              static_cast<uint16_t>(contract::ContractError::VersionMismatch));
static_assert(static_cast<uint16_t>(ErrorCode::CompileFailed) ==
              static_cast<uint16_t>(contract::ContractError::CompileFailed));
static_assert(static_cast<uint16_t>(ErrorCode::IOError) ==
              static_cast<uint16_t>(contract::ContractError::IOError));
static_assert(static_cast<uint16_t>(ErrorCode::UnsupportedPlatform) ==
              static_cast<uint16_t>(contract::ContractError::UnsupportedPlatform));
static_assert(static_cast<uint16_t>(ErrorCode::DeviceLost) ==
              static_cast<uint16_t>(contract::ContractError::DeviceLost));
static_assert(static_cast<uint16_t>(ErrorCode::SurfaceLost) ==
              static_cast<uint16_t>(contract::ContractError::SurfaceLost));
static_assert(static_cast<uint16_t>(ErrorCode::InternalError) ==
              static_cast<uint16_t>(contract::ContractError::InternalError));
static_assert(static_cast<uint16_t>(ErrorCode::Canceled) ==
              static_cast<uint16_t>(contract::ContractError::Canceled));
static_assert(static_cast<uint16_t>(ErrorCode::QuotaExceeded) ==
              static_cast<uint16_t>(contract::ContractError::QuotaExceeded));
static_assert(static_cast<uint16_t>(ErrorCode::IncompatibleContent) ==
              static_cast<uint16_t>(contract::ContractError::IncompatibleContent));
static_assert(static_cast<uint16_t>(ErrorCode::OutOfMemory) ==
              static_cast<uint16_t>(contract::ContractError::OutOfMemory));
static_assert(static_cast<uint16_t>(ErrorCode::SizeOverflow) ==
              static_cast<uint16_t>(contract::ContractError::SizeOverflow));
static_assert(static_cast<uint16_t>(ErrorCode::InvalidAlignment) ==
              static_cast<uint16_t>(contract::ContractError::InvalidAlignment));
static_assert(static_cast<uint16_t>(ErrorCode::CrossContext) ==
              static_cast<uint16_t>(contract::ContractError::CrossContext));
static_assert(static_cast<uint16_t>(ErrorCode::DuplicateKey) ==
              static_cast<uint16_t>(contract::ContractError::DuplicateKey));
static_assert(static_cast<uint16_t>(ErrorCode::InvalidEncoding) ==
              static_cast<uint16_t>(contract::ContractError::InvalidEncoding));
static_assert(static_cast<uint16_t>(ErrorCode::Overflow) ==
              static_cast<uint16_t>(contract::ContractError::Overflow));
static_assert(static_cast<uint16_t>(ErrorCode::SingularMatrix) ==
              static_cast<uint16_t>(contract::ContractError::SingularMatrix));
static_assert(static_cast<uint16_t>(ErrorCode::StaleLease) ==
              static_cast<uint16_t>(contract::ContractError::StaleLease));
static_assert(static_cast<uint16_t>(ErrorCode::BufferTooSmall) ==
              static_cast<uint16_t>(contract::ContractError::BufferTooSmall));

// ============================================================================
// Exact Timebase <-> Nanosecond Conversions (1.44 GHz <-> 1.0 GHz, ratio 36:25)
// ============================================================================

[[nodiscard]] constexpr uint64_t TimeUnitsToNs(int64_t units) noexcept {
    if (units <= 0) {
        return 0u;
    }
    const uint64_t u = static_cast<uint64_t>(units);
    // Split quotient and remainder by 36 to avoid u64 overflow for large values.
    const uint64_t q = u / 36u;
    const uint64_t r = u % 36u;
    return q * 25u + (r * 25u) / 36u;
}

[[nodiscard]] inline Result<int64_t> NsToTimeUnits(uint64_t ns) noexcept {
    const uint64_t q = ns / 25u;
    const uint64_t r = ns % 25u;
    uint64_t partA = 0u;
    if (!CheckedMulU64(q, 36u, partA)) {
        return MakeTimeError(ErrorCode::Overflow, "nanoseconds overflow timebase");
    }
    const uint64_t partB = (r * 36u) / 25u;
    uint64_t total = 0u;
    if (!CheckedAddU64(partA, partB, total) ||
        total > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        return MakeTimeError(ErrorCode::Overflow, "nanoseconds exceed int64 timebase");
    }
    return Result<int64_t>::Success(static_cast<int64_t>(total));
}

// ============================================================================
// ClockDomain, ErrorCode, FactKey, WorldObservation, Handle & DeviceAdvanceKey
// ============================================================================

[[nodiscard]] constexpr contract::ContractError ToContractError(ErrorCode code) noexcept {
    return static_cast<contract::ContractError>(static_cast<uint16_t>(code));
}

[[nodiscard]] constexpr ErrorCode FromContractError(contract::ContractError code) noexcept {
    return static_cast<ErrorCode>(static_cast<uint16_t>(code));
}

[[nodiscard]] constexpr contract::ClockDomain ToContractClockDomain(ClockDomain domain) noexcept {
    switch (domain) {
    case ClockDomain::FixedUpdate:
        return contract::ClockDomain::SimulationFixed;
    case ClockDomain::Presentation:
        return contract::ClockDomain::VisualFrame;
    case ClockDomain::UiUnscaled:
        return contract::ClockDomain::UiUnscaled;
    case ClockDomain::Instance:
        return contract::ClockDomain::InstanceLocal;
    case ClockDomain::MonotonicWall:
    default:
        return contract::ClockDomain::MonotonicWall;
    }
}

[[nodiscard]] constexpr ClockDomain FromContractClockDomain(contract::ClockDomain domain) noexcept {
    switch (domain) {
    case contract::ClockDomain::SimulationFixed:
        return ClockDomain::FixedUpdate;
    case contract::ClockDomain::VisualFrame:
        return ClockDomain::Presentation;
    case contract::ClockDomain::UiUnscaled:
        return ClockDomain::UiUnscaled;
    case contract::ClockDomain::InstanceLocal:
        return ClockDomain::Instance;
    case contract::ClockDomain::MonotonicWall:
    default:
        return ClockDomain::MonotonicWall;
    }
}

[[nodiscard]] constexpr contract::FactKey ToContractFactKey(const FactKey& key) noexcept {
    if (key.phase > UINT16_MAX) {
        return contract::FactKey{};
    }
    contract::FactKey out{};
    out.session = key.session;
    out.world = contract::WorldKey{key.worldKey};
    out.tick = key.tick;
    out.sourceKey = key.sourceKey;
    out.producerOrder = key.producerOrder;
    out.ordinal = key.ordinal;
    out.phase = static_cast<uint16_t>(key.phase);
    out.channel = key.channel;
    out.subIndex = static_cast<uint32_t>(key.subIndex);
    return out;
}

[[nodiscard]] constexpr FactKey FromContractFactKey(const contract::FactKey& key) noexcept {
    if (key.subIndex > UINT16_MAX) {
        return FactKey{};
    }
    FactKey out{};
    out.session = key.session;
    out.worldKey = key.world.raw;
    out.tick = key.tick;
    out.phase = static_cast<uint32_t>(key.phase);
    out.producerOrder = key.producerOrder;
    out.sourceKey = key.sourceKey;
    out.ordinal = key.ordinal;
    out.channel = key.channel;
    out.subIndex = static_cast<uint16_t>(key.subIndex);
    return out;
}

[[nodiscard]] constexpr contract::WorldObservation ToContractWorldObservation(const WorldTimeObservation& obs) noexcept {
    contract::WorldObservation out{};
    out.session = obs.session;
    out.world = contract::WorldKey{obs.worldKey};
    out.lastCommittedTick = obs.lastCommittedTick;
    out.kernelLifecycleGen = obs.lifecycleGeneration;
    out.presentationUpdateSeq = obs.presentationUpdateSeq;
    out.monotonicWallDtNs = TimeUnitsToNs(obs.wallDeltaUnits);
    out.fixedDtNs = TimeUnitsToNs(obs.fixedStepUnits);
    out.visualDtNs = TimeUnitsToNs(obs.visualDeltaUnits);
    out.uiUnscaledDtNs = TimeUnitsToNs(obs.uiUnscaledDeltaUnits);
    uint32_t flags = 0u;
    if (obs.worldPaused || obs.hostBlocked) {
        flags |= 0x1u;
    }
    if (obs.baselineResetFrame) {
        flags |= 0x2u;
    }
    if (obs.exactStepMode) {
        flags |= 0x4u;
    }
    out.flags = flags;
    return out;
}

[[nodiscard]] constexpr contract::PresentationHandle ToContractPresentationHandle(const PlaybackRootId& id,
                                                                                  contract::ObjectKind kind) noexcept {
    if (id.playGeneration > UINT32_MAX) {
        return contract::PresentationHandle{};
    }
    contract::PresentationHandle out{};
    out.session = id.session;
    out.world = contract::WorldKey{id.worldKey};
    out.slot = id.slot;
    out.generation = id.slotGeneration;
    out.playGeneration = static_cast<uint32_t>(id.playGeneration);
    out.kind = kind;
    out.reserved = 0u;
    return out;
}

[[nodiscard]] constexpr PlaybackRootId FromContractPresentationHandle(const contract::PresentationHandle& h) noexcept {
    PlaybackRootId out{};
    out.session = h.session;
    out.worldKey = h.world.raw;
    out.slot = h.slot;
    out.slotGeneration = h.generation;
    out.playGeneration = static_cast<uint64_t>(h.playGeneration);
    return out;
}

[[nodiscard]] constexpr contract::DeviceAdvanceKey ToContractDeviceAdvanceKey(const DeviceAdvanceKey& key) noexcept {
    if (key.group.playGeneration > UINT32_MAX) {
        return contract::DeviceAdvanceKey{};
    }
    contract::DeviceAdvanceKey out{};
    out.deviceGeneration = key.deviceEpoch;
    out.world = contract::WorldKey{key.group.worldKey};
    out.instanceSlot = key.group.instanceSlot;
    out.instanceGeneration = key.group.instanceGeneration;
    out.playGeneration = static_cast<uint32_t>(key.group.playGeneration);
    out.emitterGroup = key.group.emitterGroupId;
    out.firstStep = key.firstStep;
    out.lastStep = key.lastStep;
    return out;
}

[[nodiscard]] constexpr DeviceAdvanceKey FromContractDeviceAdvanceKey(const contract::DeviceAdvanceKey& key) noexcept {
    DeviceAdvanceKey out{};
    out.deviceEpoch = key.deviceGeneration;
    out.group.worldKey = key.world.raw;
    out.group.instanceSlot = key.instanceSlot;
    out.group.instanceGeneration = key.instanceGeneration;
    out.group.playGeneration = static_cast<uint64_t>(key.playGeneration);
    out.group.emitterGroupId = key.emitterGroup;
    out.firstStep = key.firstStep;
    out.lastStep = key.lastStep;
    return out;
}

[[nodiscard]] constexpr contract::FirstError ToContractFirstError(const QueueOverflowDetail& detail,
                                                                  contract::ErrorStage stage) noexcept {
    const uint32_t reqCap = detail.requiredCount > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(detail.requiredCount);
    const uint32_t availCap =
        detail.availableCount > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(detail.availableCount);
    return contract::FirstError::Make(contract::ContractError::OutOfCapacity, stage, detail.firstFailingOpIndex,
                                      UINT32_MAX, 0u, detail.firstFailingKey.sourceKey,
                                      static_cast<uint64_t>(detail.queueId), reqCap, availCap);
}

static_assert(TimeUnitsToNs(kTimeUnitsPer128thSecond) == UINT64_C(7812500));
static_assert(TimeUnitsToNs(kTimeUnitsPerSecond) == contract::kNsPerSecond);

} // namespace nova::presentation::time
