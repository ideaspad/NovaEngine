// Standalone compile check: MUST compile without any daScript include paths or STL containers.
#include "host_state.hpp"
#include "script_bridge.hpp"

namespace nova::script_probe {

namespace {

[[nodiscard]] constexpr bool CheckLayoutNegativeCases() noexcept {
    HostStateLayout badOffset = ExpectedHostStateLayout();
    badOffset.fields[6].offset += 4u;
    if (ValidateHostStateLayout(badOffset) != kBadLayout) {
        return false;
    }

    HostStateLayout badSize = ExpectedHostStateLayout();
    badSize.structSize = 44u;
    if (ValidateHostStateLayout(badSize) != kBadLayout) {
        return false;
    }

    HostStateLayout badAlign = ExpectedHostStateLayout();
    badAlign.structAlign = 4u;
    if (ValidateHostStateLayout(badAlign) != kBadLayout) {
        return false;
    }

    HostStateLayout badNonPow2 = ExpectedHostStateLayout();
    badNonPow2.structAlign = 6u;
    if (ValidateHostStateLayout(badNonPow2) != kBadLayout) {
        return false;
    }

    HostStateLayout badPtrSize = ExpectedHostStateLayout();
    badPtrSize.pointerSize = 0u;
    if (ValidateHostStateLayout(badPtrSize) != kBadLayout) {
        return false;
    }

    HostStateLayout badNullName = ExpectedHostStateLayout();
    badNullName.fields[0].name = nullptr;
    if (ValidateHostStateLayout(badNullName) != kBadLayout) {
        return false;
    }

    HostStateLayout badWrongName = ExpectedHostStateLayout();
    badWrongName.fields[1].name = "tick";
    if (ValidateHostStateLayout(badWrongName) != kBadLayout) {
        return false;
    }

    HostStateLayout badFieldSize = ExpectedHostStateLayout();
    badFieldSize.fields[9].size = 0u;
    if (ValidateHostStateLayout(badFieldSize) != kBadLayout) {
        return false;
    }

    HostStateLayout badOverflow = ExpectedHostStateLayout();
    badOverflow.fields[9].size = UINT32_MAX;
    if (ValidateHostStateLayout(badOverflow) != kBadLayout) {
        return false;
    }

    HostStateLayout badFieldCount = ExpectedHostStateLayout();
    badFieldCount.fieldCount = 9u;
    if (ValidateHostStateLayout(badFieldCount) != kBadLayout) {
        return false;
    }

    return true;
}

[[nodiscard]] constexpr bool CheckStepInputGuards() noexcept {
    HostState base{};
    if (ValidateStepInput(base, 1, 0, 0) != kOk) {
        return false;
    }
    if (ValidateStepInput(base, 1, kMaxClicksPerTick, 0) != kOk) {
        return false;
    }
    if (ValidateStepInput(base, 0, 0, 0) != kBadTick) {
        return false;
    }
    if (ValidateStepInput(base, 2, 0, 0) != kBadTick) {
        return false;
    }
    if (ValidateStepInput(base, 1, -1, 0) != kLimit) {
        return false;
    }
    if (ValidateStepInput(base, 1, kMaxClicksPerTick + 1, 0) != kLimit) {
        return false;
    }

    HostState atEnd{};
    atEnd.tick = kMaxTicks;
    if (ValidateStepInput(atEnd, kMaxTicks + 1, 0, 0) != kLimit) {
        return false;
    }

    HostState maxTick{};
    maxTick.tick = INT32_MAX;
    if (ValidateStepInput(maxTick, 0, 0, 0) != kLimit) {
        return false;
    }

    HostState nearScoreMax{};
    nearScoreMax.score = INT32_MAX - 5;
    if (ValidateStepInput(nearScoreMax, 1, 1, 0) != kLimit) {
        return false;
    }

    HostState nearXMax{};
    nearXMax.x = INT32_MAX - 8;
    if (ValidateStepInput(nearXMax, 1, 1, 0) != kLimit) {
        return false;
    }

    if (ValidateStepInput(base, 1, 1, INT32_MAX) != kLimit) {
        return false;
    }
    return true;
}

constexpr HostBindings kEmptyBindings{};

} // namespace

static_assert(sizeof(HostState) == 48);
static_assert(alignof(HostState) == 8);
static_assert(CheckLayoutNegativeCases());
static_assert(CheckStepInputGuards());
static_assert(ValidateHostBindings(kEmptyBindings) == kMissingBinding);

[[nodiscard]] int32_t VerifyStandaloneHeaderContract() noexcept {
    HostStateLayout bad = ExpectedHostStateLayout();
    bad.fields[6].offset += 4u;
    if (ValidateHostStateLayout(bad) != kBadLayout) {
        return -1;
    }
    if (ValidateHostStateLayout(ExpectedHostStateLayout()) != kOk) {
        return -2;
    }
    if (ValidateHostBindings(kEmptyBindings) != kMissingBinding) {
        return -3;
    }
    HostState state{};
    if (ValidateStepInput(state, 1, 1, 0) != kOk) {
        return -4;
    }
    return 0;
}

} // namespace nova::script_probe
