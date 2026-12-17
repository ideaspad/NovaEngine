#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::script_probe {

constexpr int32_t kOk = 0;
constexpr int32_t kNotReady = -1;
constexpr int32_t kBadTick = -2;
constexpr int32_t kLimit = -3;
constexpr int32_t kUnknownField = -4;
constexpr int32_t kBadLayout = -10;
constexpr int32_t kScriptCompileFailed = -11;
constexpr int32_t kScriptPolicyRejected = -12;
constexpr int32_t kScriptPanic = -20;
constexpr int32_t kUnknownProgram = -30;
constexpr int32_t kMissingBinding = -40;
constexpr int32_t kUnsupported = -50;

constexpr int32_t kMaxTicks = 3600;
constexpr int32_t kMaxClicksPerTick = 32;
constexpr int32_t kInitialX = 360;
constexpr int32_t kInitialY = 640;
constexpr uint64_t kDefaultWorldKey = 0x0000000100000001ULL;
constexpr uint64_t kDefaultEntityHandle = 0x000000020000002AULL;

struct alignas(8) HostState {
    int32_t tick = 0;
    int32_t score = 0;
    int32_t x = kInitialX;
    int32_t y = kInitialY;
    int32_t actionSeq = 0;
    int32_t events = 0;
    uint64_t worldKey = kDefaultWorldKey;
    uint64_t entityHandle = kDefaultEntityHandle;
    int32_t lastError = 0;
    int32_t reserved = 0;
};

static_assert(sizeof(HostState) == 48);
static_assert(alignof(HostState) == 8);
static_assert(offsetof(HostState, tick) == 0);
static_assert(offsetof(HostState, score) == 4);
static_assert(offsetof(HostState, x) == 8);
static_assert(offsetof(HostState, y) == 12);
static_assert(offsetof(HostState, actionSeq) == 16);
static_assert(offsetof(HostState, events) == 20);
static_assert(offsetof(HostState, worldKey) == 24);
static_assert(offsetof(HostState, entityHandle) == 32);
static_assert(offsetof(HostState, lastError) == 40);
static_assert(offsetof(HostState, reserved) == 44);

constexpr uint32_t kHostStateFieldCount = 10;

struct FieldLayout {
    const char* name = nullptr;
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t align = 0;
};

struct HostStateLayout {
    uint32_t structSize = 0;
    uint32_t structAlign = 0;
    uint32_t pointerSize = 0;
    uint32_t fieldCount = 0;
    FieldLayout fields[kHostStateFieldCount]{};
};

[[nodiscard]] constexpr bool IsPowerOfTwo(uint32_t value) noexcept {
    return value != 0 && (value & (value - 1u)) == 0;
}

[[nodiscard]] constexpr HostStateLayout ExpectedHostStateLayout() noexcept {
    HostStateLayout layout{};
    layout.structSize = static_cast<uint32_t>(sizeof(HostState));
    layout.structAlign = static_cast<uint32_t>(alignof(HostState));
    layout.pointerSize = static_cast<uint32_t>(sizeof(void*));
    layout.fieldCount = kHostStateFieldCount;
    layout.fields[0] = {"tick", static_cast<uint32_t>(offsetof(HostState, tick)), 4u, 4u};
    layout.fields[1] = {"score", static_cast<uint32_t>(offsetof(HostState, score)), 4u, 4u};
    layout.fields[2] = {"x", static_cast<uint32_t>(offsetof(HostState, x)), 4u, 4u};
    layout.fields[3] = {"y", static_cast<uint32_t>(offsetof(HostState, y)), 4u, 4u};
    layout.fields[4] = {"actionSeq", static_cast<uint32_t>(offsetof(HostState, actionSeq)), 4u, 4u};
    layout.fields[5] = {"events", static_cast<uint32_t>(offsetof(HostState, events)), 4u, 4u};
    layout.fields[6] = {"worldKey", static_cast<uint32_t>(offsetof(HostState, worldKey)), 8u, 8u};
    layout.fields[7] = {"entityHandle", static_cast<uint32_t>(offsetof(HostState, entityHandle)), 8u, 8u};
    layout.fields[8] = {"lastError", static_cast<uint32_t>(offsetof(HostState, lastError)), 4u, 4u};
    layout.fields[9] = {"reserved", static_cast<uint32_t>(offsetof(HostState, reserved)), 4u, 4u};
    return layout;
}

[[nodiscard]] constexpr int32_t ValidateHostStateLayout(const HostStateLayout& candidate) noexcept {
    const HostStateLayout expected = ExpectedHostStateLayout();
    if (!IsPowerOfTwo(candidate.structAlign) || candidate.structAlign != expected.structAlign) {
        return kBadLayout;
    }
    if (candidate.structSize != expected.structSize || candidate.fieldCount != expected.fieldCount) {
        return kBadLayout;
    }
    uint32_t prevEnd = 0;
    for (uint32_t i = 0; i < expected.fieldCount; ++i) {
        const FieldLayout& got = candidate.fields[i];
        const FieldLayout& want = expected.fields[i];
        if (!IsPowerOfTwo(got.align) || got.align != want.align) {
            return kBadLayout;
        }
        if (got.offset > candidate.structSize || got.size > candidate.structSize - got.offset) {
            return kBadLayout;
        }
        if ((got.offset & (got.align - 1u)) != 0 || got.offset < prevEnd) {
            return kBadLayout;
        }
        if (got.offset != want.offset || got.size != want.size) {
            return kBadLayout;
        }
        prevEnd = got.offset + got.size;
    }
    return kOk;
}

static_assert(ValidateHostStateLayout(ExpectedHostStateLayout()) == kOk);

using ScoreEventFn = void (*)(uint64_t worldKey,
                              uint64_t entityHandle,
                              int32_t tick,
                              int32_t score,
                              int32_t x,
                              void* userData) noexcept;

struct HostBindings {
    ScoreEventFn onScoreEvent = nullptr;
    void* userData = nullptr;
};

} // namespace nova::script_probe
