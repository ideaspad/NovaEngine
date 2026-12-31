// Strictly zero-STL C++20 contract tests for the Android host state machine
// (shells/android/library/host.cpp and shells/android/library/native_activity.cpp).
//
// Supports two build modes:
//   1. Standalone (default): pure compile-time + runtime contract verification
//      of flag bitmasks, pointer capture/cancel generation invariants, viewport
//      bounds/overflow guards, and stop/release cleanup state transitions.
//   2. Full harness (-DNOVA_ANDROID_CONTRACT_HARNESS=1): links directly against
//      shells/android/library/host.cpp, shells/android/library/native_activity.cpp
//      (for native builds), and engine/library/src/runtime.cpp with deterministic
//      zero-STL Android/App shims driven by run_host_contracts.py.

#include <inttypes.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(NOVA_ANDROID_CONTRACT_HARNESS)
#include "android_contract_stubs.hpp"
#include "application.hpp"
#include <android/input.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <nova/frame.hpp>
#include <nova/runtime.hpp>

extern "C" {
const char* NovaAndroidBackendName() noexcept;
int NovaAndroidStart(void* entry, void* nativeWindow, const char* contentRoot, int width, int height) noexcept;
int NovaAndroidState(int flags, void* nativeWindow, int width, int height) noexcept;
int NovaAndroidInput(int kind, int code, int x, int y) noexcept;
int NovaAndroidTick() noexcept;
int NovaAndroidStop() noexcept;
#if !NOVA_LIBRARY_MANAGED
void ANativeActivity_onCreate(ANativeActivity* activity, void* savedState, size_t savedStateSize);
#endif
}
#endif

namespace nova::android_contracts {
namespace {

// Bitmask contract shared by shells/android/library/host.cpp and native_activity.cpp.
constexpr int kFocus = 1;
constexpr int kVisible = 2;
constexpr int kLost = 4;
constexpr int kSized = 8;
constexpr int kCancel = 16;
constexpr int kActive = kFocus | kVisible | kSized;
constexpr int kValidFlagsMask = kActive | kLost | kCancel;

// Input kind contract from nova::InputKind (Press=0, Release=1, Capture=2, Uncapture=3).
constexpr int kKindPress = 0;
constexpr int kKindRelease = 1;
constexpr int kKindCapture = 2;
constexpr int kKindUncapture = 3;

// Compile-time bitmask invariants.
static_assert(kFocus == (1 << 0));
static_assert(kVisible == (1 << 1));
static_assert(kLost == (1 << 2));
static_assert(kSized == (1 << 3));
static_assert(kCancel == (1 << 4));
static_assert((kFocus & kVisible) == 0);
static_assert(((kFocus | kVisible) & kLost) == 0);
static_assert(((kFocus | kVisible | kLost) & kSized) == 0);
static_assert(((kFocus | kVisible | kLost | kSized) & kCancel) == 0);
static_assert(kActive == 11);
static_assert(kValidFlagsMask == 31);
static_assert((kActive & kLost) == 0);
static_assert((kActive & kCancel) == 0);

[[nodiscard]] constexpr bool IsValidFlags(int flags) noexcept {
    return (flags & ~kValidFlagsMask) == 0;
}

[[nodiscard]] constexpr bool IsActiveFlags(int flags) noexcept {
    return IsValidFlags(flags) && ((flags & ~kCancel) == kActive);
}

[[nodiscard]] constexpr bool IsValidExtentForLimit(int width, int height, uint64_t maxBytes) noexcept {
    return width > 0 && height > 0 &&
           static_cast<uint64_t>(width) * static_cast<uint64_t>(height) <= maxBytes / 4u;
}

[[nodiscard]] constexpr bool IsValidExtent(int width, int height) noexcept {
    return IsValidExtentForLimit(width, height, static_cast<uint64_t>(SIZE_MAX));
}

[[nodiscard]] constexpr bool IsValidInputPair(int kind, int code) noexcept {
    return kind >= kKindPress && kind <= kKindUncapture && code == kind / 2;
}

[[nodiscard]] constexpr bool IsCaptureInBounds(int kind, int x, int y, uint32_t width, uint32_t height) noexcept {
    if (kind != kKindCapture) {
        return true;
    }
    return x >= 0 && y >= 0 && static_cast<uint32_t>(x) < width && static_cast<uint32_t>(y) < height;
}

// Compile-time verification of flag masks, extent bounds, and input pairs.
static_assert(IsValidFlags(0));
static_assert(IsValidFlags(kValidFlagsMask));
static_assert(!IsValidFlags(32));
static_assert(!IsValidFlags(-1));
static_assert(!IsValidFlags(INT_MIN));
static_assert(!IsValidFlags(kActive | 32));

static_assert(IsActiveFlags(kActive));
static_assert(IsActiveFlags(kActive | kCancel));
static_assert(!IsActiveFlags(kActive | kLost));
static_assert(!IsActiveFlags(kActive | kLost | kCancel));
static_assert(!IsActiveFlags(kFocus | kVisible));
static_assert(!IsActiveFlags(kFocus | kSized));
static_assert(!IsActiveFlags(kVisible | kSized));
static_assert(!IsActiveFlags(0));

static_assert(IsValidExtentForLimit(1, 1, 0xFFFFFFFFu));
static_assert(IsValidExtentForLimit(1080, 2400, 0xFFFFFFFFu));
static_assert(IsValidExtentForLimit(32767, 32768, 0xFFFFFFFFu));
static_assert(!IsValidExtentForLimit(32768, 32768, 0xFFFFFFFFu)); // 32768*32768*4 = 4GiB > UINT32_MAX
static_assert(!IsValidExtentForLimit(65536, 65536, 0xFFFFFFFFu));
static_assert(!IsValidExtentForLimit(0, 100, 0xFFFFFFFFu));
static_assert(!IsValidExtentForLimit(100, 0, 0xFFFFFFFFu));
static_assert(!IsValidExtentForLimit(-1, 100, 0xFFFFFFFFu));
static_assert(!IsValidExtentForLimit(100, -1, 0xFFFFFFFFu));
static_assert(!IsValidExtentForLimit(INT_MIN, 1, 0xFFFFFFFFu));

static_assert(IsValidInputPair(kKindPress, 0));
static_assert(IsValidInputPair(kKindRelease, 0));
static_assert(IsValidInputPair(kKindCapture, 1));
static_assert(IsValidInputPair(kKindUncapture, 1));
static_assert(!IsValidInputPair(-1, 0));
static_assert(!IsValidInputPair(4, 2));
static_assert(!IsValidInputPair(kKindPress, 1));
static_assert(!IsValidInputPair(kKindRelease, 1));
static_assert(!IsValidInputPair(kKindCapture, 0));
static_assert(!IsValidInputPair(kKindCapture, 2));
static_assert(!IsValidInputPair(kKindUncapture, 0));
static_assert(!IsValidInputPair(kKindUncapture, -1));

static_assert(IsCaptureInBounds(kKindCapture, 0, 0, 640, 480));
static_assert(IsCaptureInBounds(kKindCapture, 639, 479, 640, 480));
static_assert(!IsCaptureInBounds(kKindCapture, -1, 0, 640, 480));
static_assert(!IsCaptureInBounds(kKindCapture, 0, -1, 640, 480));
static_assert(!IsCaptureInBounds(kKindCapture, 640, 0, 640, 480));
static_assert(!IsCaptureInBounds(kKindCapture, 0, 480, 640, 480));
static_assert(!IsCaptureInBounds(kKindCapture, 0, 0, 0, 0));
static_assert(IsCaptureInBounds(kKindUncapture, -100, 9999, 640, 480));
static_assert(IsCaptureInBounds(kKindPress, -1, -1, 640, 480));
static_assert(IsCaptureInBounds(kKindRelease, 9999, 9999, 640, 480));

struct TestContext {
    uint32_t assertions = 0;
    uint32_t failures = 0;
};

TestContext g_ctx{};

void Check(bool condition, const char* expr, int line) noexcept {
    ++g_ctx.assertions;
    if (!condition) {
        ++g_ctx.failures;
        fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
    }
}

#define NOVA_CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

// Standalone pure-model verification of the bitmask matrix, pointer capture/cancel
// generation invariants, viewport bounds, and stop/release cleanup semantics.
void RunPureContractSuite() noexcept {
    // 1. Exhaustive 32-state flag bitmask truth table.
    uint32_t activeCount = 0;
    for (int flags = 0; flags <= kValidFlagsMask; ++flags) {
        NOVA_CHECK(IsValidFlags(flags));
        const bool expectedActive = (flags == kActive) || (flags == (kActive | kCancel));
        const bool computedActive = IsActiveFlags(flags);
        NOVA_CHECK(computedActive == expectedActive);
        if (computedActive) {
            ++activeCount;
        }
        if ((flags & kLost) != 0) {
            NOVA_CHECK(!computedActive);
        }
        if ((flags & kFocus) == 0 || (flags & kVisible) == 0 || (flags & kSized) == 0) {
            NOVA_CHECK(!computedActive);
        }
    }
    NOVA_CHECK(activeCount == 2u);

    // Invalid bit rejection sweep.
    const int kInvalidFlags[] = {
        32, 64, 128, 256, -1, -16, INT_MIN, INT_MAX, kActive | 32, kValidFlagsMask | 64,
    };
    for (int bad : kInvalidFlags) {
        NOVA_CHECK(!IsValidFlags(bad));
        NOVA_CHECK(!IsActiveFlags(bad));
    }

    // 2. Viewport extent bounds and overflow checks.
    NOVA_CHECK(IsValidExtent(1, 1));
    NOVA_CHECK(IsValidExtent(1080, 2400));
    NOVA_CHECK(IsValidExtent(3840, 2160));
    NOVA_CHECK(!IsValidExtent(0, 0));
    NOVA_CHECK(!IsValidExtent(0, 1080));
    NOVA_CHECK(!IsValidExtent(1080, 0));
    NOVA_CHECK(!IsValidExtent(-1, 1080));
    NOVA_CHECK(!IsValidExtent(1080, -1));
    NOVA_CHECK(!IsValidExtent(INT_MIN, 1));
    NOVA_CHECK(!IsValidExtent(1, INT_MIN));

    // Verify 32-bit size_t pixel buffer overflow boundary (width * height * 4 <= UINT32_MAX).
    NOVA_CHECK(IsValidExtentForLimit(32768, 32767, 0xFFFFFFFFu));
    NOVA_CHECK(!IsValidExtentForLimit(32768, 32768, 0xFFFFFFFFu));
    NOVA_CHECK(!IsValidExtentForLimit(46341, 46341, 0xFFFFFFFFu));
    NOVA_CHECK(IsValidExtentForLimit(1073741823, 1, 0xFFFFFFFFu));
    NOVA_CHECK(!IsValidExtentForLimit(1073741824, 1, 0xFFFFFFFFu));

    // 3. Input kind/code and viewport capture boundary checks.
    const uint32_t w = 1080;
    const uint32_t h = 2400;
    NOVA_CHECK(IsCaptureInBounds(kKindCapture, 0, 0, w, h));
    NOVA_CHECK(IsCaptureInBounds(kKindCapture, static_cast<int>(w - 1), 0, w, h));
    NOVA_CHECK(IsCaptureInBounds(kKindCapture, 0, static_cast<int>(h - 1), w, h));
    NOVA_CHECK(IsCaptureInBounds(kKindCapture, static_cast<int>(w - 1), static_cast<int>(h - 1), w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, -1, 0, w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, 0, -1, w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, static_cast<int>(w), 0, w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, 0, static_cast<int>(h), w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, static_cast<int>(w), static_cast<int>(h), w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, INT_MAX, 0, w, h));
    NOVA_CHECK(!IsCaptureInBounds(kKindCapture, 0, INT_MIN, w, h));

    // Uncapture/Press/Release are valid even outside surface bounds (drag-out release).
    NOVA_CHECK(IsCaptureInBounds(kKindUncapture, -50, -50, w, h));
    NOVA_CHECK(IsCaptureInBounds(kKindUncapture, static_cast<int>(w + 100), static_cast<int>(h + 100), w, h));
    NOVA_CHECK(IsCaptureInBounds(kKindPress, -1, -1, w, h));
    NOVA_CHECK(IsCaptureInBounds(kKindRelease, static_cast<int>(w + 1), static_cast<int>(h + 1), w, h));
}

#if defined(NOVA_ANDROID_CONTRACT_HARNESS)

int AsInt(nova::Status s) noexcept {
    return static_cast<int>(s);
}

bool HasLogContaining(const char* needle) noexcept {
    const uint32_t count = nova::test_stubs::LogCount();
    for (uint32_t i = 0; i < count; ++i) {
        const char* line = nova::test_stubs::LogLine(i);
        if (line && strstr(line, needle) != nullptr) {
            return true;
        }
    }
    return false;
}

uint32_t CountLogsContaining(const char* needle) noexcept {
    uint32_t matches = 0;
    const uint32_t count = nova::test_stubs::LogCount();
    for (uint32_t i = 0; i < count; ++i) {
        const char* line = nova::test_stubs::LogLine(i);
        if (line && strstr(line, needle) != nullptr) {
            ++matches;
        }
    }
    return matches;
}

#if NOVA_LIBRARY_MANAGED
uint32_t GoodManagedEntry(decltype(&NovaLangBind) bindFn, NovaLangGame* out) noexcept {
    if (!bindFn || !out) {
        return 1;
    }
    out->bound = 1;
    return NOVA_LANG_OK;
}

uint32_t FailingManagedEntry(decltype(&NovaLangBind), NovaLangGame*) noexcept {
    return 7;
}

void* ValidEntryPtr() noexcept {
    return reinterpret_cast<void*>(&GoodManagedEntry);
}
#else
void* ValidEntryPtr() noexcept {
    return nullptr;
}
#endif

// Case 1: Exhaustive bitmask flag contracts against real host.cpp + runtime.cpp.
void CaseBitmaskMatrix() noexcept {
    nova::test_stubs::Reset();

    // Backend name contract.
#if defined(NOVA_ANDROID_BACKEND_VULKAN)
    NOVA_CHECK(strcmp(NovaAndroidBackendName(), "vulkan") == 0);
#else
    NOVA_CHECK(strcmp(NovaAndroidBackendName(), "gles3") == 0);
#endif

    // Pre-start contracts.
    ANativeWindow win1{1080, 2400, 0};
    NOVA_CHECK(NovaAndroidState(kActive, &win1, 1080, 2400) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Unavailable));
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win1.refCount == 0);

    // Start validly.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(win1.refCount == 1);
    NOVA_CHECK(HasLogContaining("\"event\":\"application\""));
    NOVA_CHECK(HasLogContaining("\"status\":0"));

    // Double start rejected without leaking window ref.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 1080, 2400) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(win1.refCount == 1);

    // Invalid flag bits rejected cleanly.
    const int kBadFlags[] = {32, 64, -1, INT_MIN, kActive | 32, 0x100};
    for (int bad : kBadFlags) {
        NOVA_CHECK(NovaAndroidState(bad, &win1, 1080, 2400) == AsInt(nova::Status::Invalid));
    }

    // Sweep all 32 valid flag combinations (0..31) on the live host.
    const nova::RuntimeToken rt = nova::test_stubs::CurrentRuntime();
    for (int flags = 0; flags <= kValidFlagsMask; ++flags) {
        // Restore clean active state before each bitmask transition.
        NOVA_CHECK(NovaAndroidState(kActive, &win1, 1080, 2400) == AsInt(nova::Status::Ok));
        nova::InputState before{};
        NOVA_CHECK(nova::QueryInput(rt, before) == nova::Status::Ok);
        NOVA_CHECK(before.focused && !before.suspended);

        const uint64_t genBefore = before.generation;
        const int rc = NovaAndroidState(flags, &win1, 1080, 2400);
        NOVA_CHECK(rc == AsInt(nova::Status::Ok));

        nova::InputState after{};
        NOVA_CHECK(nova::QueryInput(rt, after) == nova::Status::Ok);

        const bool expectActive = (flags == kActive) || (flags == (kActive | kCancel));
        if (expectActive) {
            NOVA_CHECK(after.focused);
            NOVA_CHECK(!after.suspended);
            if ((flags & kCancel) != 0) {
                // kActive | kCancel suspends (bumping generation) then immediately resumes.
                NOVA_CHECK(after.generation == genBefore + 1);
            } else {
                NOVA_CHECK(after.generation == genBefore);
            }
            // Active host accepts valid input.
            NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 100, 200) == AsInt(nova::Status::Ok));
        } else {
            // Non-active flag combination suspends and revokes focus, bumping generation.
            NOVA_CHECK(!after.focused);
            NOVA_CHECK(after.suspended);
            NOVA_CHECK(after.generation == genBefore + 1);
            NOVA_CHECK(after.pressed == 0);
            NOVA_CHECK(after.captured == 0);
            // Suspended host refuses input with Unavailable and Tick returns Pending.
            NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 100, 200) == AsInt(nova::Status::Unavailable));
            NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Pending));
        }
    }

    // Verify kLost cannot re-activate without a valid window & extent.
    NOVA_CHECK(NovaAndroidState(kLost | kCancel, nullptr, 0, 0) == AsInt(nova::Status::Ok));
    const uint32_t recoversBefore = nova::test_stubs::RecoverCount();
    // Attempt kActive with nullptr window while lost: must stay inactive & lost!
    NOVA_CHECK(NovaAndroidState(kActive, nullptr, 0, 0) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::RecoverCount() == recoversBefore);
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Unavailable));
    // Attempt kActive with zero extent while lost: must stay inactive & lost!
    NOVA_CHECK(NovaAndroidState(kActive, &win1, 0, 0) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::RecoverCount() == recoversBefore);
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Unavailable));
    // Recover with valid window & extent: calls app::Recover, clears lost, activates.
    NOVA_CHECK(NovaAndroidState(kActive, &win1, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::RecoverCount() == recoversBefore + 1);
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Ok));

    // Clean stop.
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win1.refCount == 0);
}

// Case 2: Pointer capture/cancel generation invariants & receipt draining.
void CasePointerCaptureCancelGenerations() noexcept {
    nova::test_stubs::Reset();

    ANativeWindow win{1080, 2400, 0};
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Ok));

    const nova::RuntimeToken rt = nova::test_stubs::CurrentRuntime();
    nova::InputState st{};
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == 1);
    NOVA_CHECK(st.focused && !st.suspended);
    NOVA_CHECK(st.pressed == 0 && st.captured == 0);

    // Capture pointer at center and press key 0.
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 540, 1200) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindPress, 0, 0, 0) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.captured == (uint64_t{1} << 1));
    NOVA_CHECK(st.pressed == (uint64_t{1} << 0));
    NOVA_CHECK(st.generation == 1);
    NOVA_CHECK(HasLogContaining("\"event\":\"input\""));

    // Stale generation (0) rejected directly by runtime QueueInput.
    uint64_t staleSerial = 0;
    NOVA_CHECK(nova::QueueInput(rt, {0, nova::InputKind::Capture, 1, false}, staleSerial) == nova::Status::Stale);

    // Cancel while active (ACTION_CANCEL -> kActive | kCancel):
    // must suspend, cancel both undelivered edges (result=0, deliveredFrame=0),
    // advance generation 1 -> 2, clear captured & pressed masks, and resume & refocus.
    const uint32_t receiptsBefore = CountLogsContaining("\"event\":\"receipt\"");
    NOVA_CHECK(NovaAndroidState(kActive | kCancel, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(CountLogsContaining("\"event\":\"receipt\"") == receiptsBefore + 2);
    NOVA_CHECK(HasLogContaining("\"result\":0,\"deliveredFrame\":0"));

    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == 2);
    NOVA_CHECK(st.captured == 0);
    NOVA_CHECK(st.pressed == 0);
    NOVA_CHECK(st.focused && !st.suspended);

    // Retired generation 1 is permanently stale.
    NOVA_CHECK(nova::QueueInput(rt, {1, nova::InputKind::Capture, 1, false}, staleSerial) == nova::Status::Stale);

    // New capture under generation 2 + drag-out uncapture + frame tick.
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 100, 200) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.captured == (uint64_t{1} << 1));
    NOVA_CHECK(NovaAndroidInput(kKindUncapture, 1, -25, 3000) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.captured == 0);

    // Tick delivers both queued edges and emits present with center pixel.
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));
    NOVA_CHECK(HasLogContaining("\"event\":\"present\""));
    NOVA_CHECK(CountLogsContaining("\"event\":\"receipt\"") == receiptsBefore + 4);
    const auto capture = nova::test_stubs::RoutedEdge(0);
    const auto release = nova::test_stubs::RoutedEdge(1);
    NOVA_CHECK(capture.kind == nova::InputKind::Capture && capture.hasPosition && capture.x == 100 && capture.y == 200);
    NOVA_CHECK(release.kind == nova::InputKind::Uncapture && release.hasPosition && release.x == -25 && release.y == 3000);

    NOVA_CHECK(NovaAndroidInput(kKindPress, 0, 15, 99) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindRelease, 0, 15, 99) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));
    const auto press = nova::test_stubs::RoutedEdge(0);
    const auto keyUp = nova::test_stubs::RoutedEdge(1);
    NOVA_CHECK(press.kind == nova::InputKind::Press && !press.hasPosition && !press.x && !press.y);
    NOVA_CHECK(keyUp.kind == nova::InputKind::Release && !keyUp.hasPosition && !keyUp.x && !keyUp.y);

    // Monotonic generation advance across focus loss, pause, resize, and surface loss.
    uint64_t prevGen = st.generation; // 2
    // Focus loss (kVisible | kSized | kCancel) -> 3
    NOVA_CHECK(NovaAndroidState(kVisible | kSized | kCancel, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == prevGen + 1);
    prevGen = st.generation;

    // Regain focus -> still 3, then Pause (kFocus | kSized | kCancel) -> 4
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kFocus | kSized | kCancel, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == prevGen + 1);
    prevGen = st.generation;

    // Resume then rotate/resize (2400x1080) -> suspends before resize -> 5
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kActive, &win, 2400, 1080) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == prevGen + 1);
    NOVA_CHECK(st.focused && !st.suspended);
    prevGen = st.generation;

    // Surface lost -> 6, then recover -> stays 6
    NOVA_CHECK(NovaAndroidState(kLost | kCancel, nullptr, 0, 0) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == prevGen + 1);
    prevGen = st.generation;
    NOVA_CHECK(NovaAndroidState(kActive, &win, 2400, 1080) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == prevGen);

    // Every earlier retired generation (1..prevGen-1) is rejected as Stale.
    for (uint64_t g = 1; g < prevGen; ++g) {
        NOVA_CHECK(nova::QueueInput(rt, {g, nova::InputKind::Capture, 1, false}, staleSerial) == nova::Status::Stale);
    }

    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
}

// Case 3: Viewport bounds validation, resize vs recover, window swap refcounting,
// and mid-tick GPU loss handling.
void CaseViewportBoundsAndSurfaceTransitions() noexcept {
    nova::test_stubs::Reset();

    ANativeWindow win1{640, 480, 0};
    ANativeWindow win2{1080, 2400, 0};
    ANativeWindow win3{720, 1280, 0};

    // Start extent & parameter rejections.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), nullptr, "/data/nova", 640, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 0, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 640, 0) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", -1, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 640, -1) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", INT_MIN, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 640, INT_MIN) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, nullptr, 640, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "", 640, 480) == AsInt(nova::Status::Invalid));

    // Content root exceeding internal 512-byte buffer (dirP[512]).
    char longRoot[520]{};
    memset(longRoot, 'a', 515);
    longRoot[515] = '\0';
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, longRoot, 640, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(win1.refCount == 0);

    // Valid start at 640x480.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 640, 480) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kActive, &win1, 640, 480) == AsInt(nova::Status::Ok));
    NOVA_CHECK(win1.refCount == 1);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == 1);

    // Input kind/code rejections.
    NOVA_CHECK(NovaAndroidInput(-1, 0, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(4, 2, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindPress, 1, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindRelease, 1, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 0, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 2, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindUncapture, 0, 10, 10) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindUncapture, -1, 10, 10) == AsInt(nova::Status::Invalid));

    // Viewport capture boundary tests for 640x480.
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 0, 0) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 639, 0) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 0, 479) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 639, 479) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, -1, 0) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 0, -1) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 640, 0) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 0, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 640, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, INT_MAX, 0) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 0, INT_MIN) == AsInt(nova::Status::Invalid));

    // Uncapture/Press/Release outside viewport bounds are allowed.
    NOVA_CHECK(NovaAndroidInput(kKindUncapture, 1, -10, -10) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindPress, 0, 9999, 9999) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindRelease, 0, -9999, -9999) == AsInt(nova::Status::Ok));

    // Same-window resize (rotation 640x480 -> 480x640): calls Resize, NOT Recover,
    // bumps targetGeneration 1 -> 2, preserves refcount == 1.
    NOVA_CHECK(NovaAndroidState(kActive, &win1, 480, 640) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::ResizeCount() == 1);
    NOVA_CHECK(nova::test_stubs::RecoverCount() == 0);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == 2);
    NOVA_CHECK(win1.refCount == 1);

    // Viewport bounds immediately reflect 480x640!
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 639, 100) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 480, 0) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 479, 639) == AsInt(nova::Status::Ok));

    // Window swap (win1 -> win2, 1080x2400): calls Recover, releases win1, holds win2.
    NOVA_CHECK(NovaAndroidState(kActive, &win2, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::ResizeCount() == 1);
    NOVA_CHECK(nova::test_stubs::RecoverCount() == 1);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == 3);
    NOVA_CHECK(win1.refCount == 0);
    NOVA_CHECK(win2.refCount == 1);

    // Failed window swap (win2 -> win3): must release win3 and keep win2 without leaking!
    nova::test_stubs::SetNextRecoverStatus(nova::Status::Failed);
    NOVA_CHECK(NovaAndroidState(kActive, &win3, 720, 1280) == AsInt(nova::Status::Failed));
    NOVA_CHECK(win3.refCount == 0);
    NOVA_CHECK(win2.refCount == 1);
    // Re-activate on win2.
    NOVA_CHECK(NovaAndroidState(kActive, &win2, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));

    // Mid-tick GPU loss with closed frame report -> Status::Cancelled, suspends & marks lost.
    nova::test_stubs::SetNextTickLoss(true);
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Cancelled));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Unavailable));

    // Recover after mid-tick loss.
    NOVA_CHECK(NovaAndroidState(kActive, &win2, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::RecoverCount() == 3);

    // Losing the device before BeginFrame cancels the capture without consuming a frame.
    nova::test_stubs::SetNextTickLoss(false);
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Cancelled));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Unavailable));

    // Bug (b) contract 1: Same-window recovery when Display stayed Ready (driver did not report
    // device loss, so app::Recover returns Status::Conflict) must fall back to app::Resize cleanly.
    const uint32_t resizesBeforeConflict = nova::test_stubs::ResizeCount();
    const uint64_t genBeforeSameWinConflict = nova::test_stubs::LastSurfaceGeneration();
    nova::test_stubs::SetNextRecoverStatus(nova::Status::Conflict);
    NOVA_CHECK(NovaAndroidState(kActive, &win2, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::ResizeCount() == resizesBeforeConflict + 1);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == genBeforeSameWinConflict + 1);
    NOVA_CHECK(win2.refCount == 1);
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));

    // Changing an ANativeWindow must not restart the application. Keep the
    // previous conflict/open-failure input and ensure no Open is attempted.
    NOVA_CHECK(NovaAndroidState(kLost | kCancel, nullptr, 0, 0) == AsInt(nova::Status::Ok));
    const uint32_t priorStops = nova::test_stubs::StopCount();
    const auto priorRuntime = nova::test_stubs::CurrentRuntime();
    const uint64_t priorGeneration = nova::test_stubs::LastSurfaceGeneration();
    nova::test_stubs::SetNextRecoverStatus(nova::Status::Conflict);
    nova::test_stubs::SetNextOpenStatus(nova::Status::Failed);
    NOVA_CHECK(NovaAndroidState(kActive, &win3, 720, 1280) == AsInt(nova::Status::Conflict));
    NOVA_CHECK(win2.refCount == 1 && win3.refCount == 0);
    NOVA_CHECK(nova::test_stubs::CurrentRuntime() == priorRuntime);
    NOVA_CHECK(nova::test_stubs::StopCount() == priorStops);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == priorGeneration);
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 9, 8) == AsInt(nova::Status::Unavailable));

    // A busy old GPU retains the old window until the quiescent retry.
    nova::test_stubs::SetNextRecoverStatus(nova::Status::Pending);
    NOVA_CHECK(NovaAndroidState(kActive, &win3, 720, 1280) == AsInt(nova::Status::Pending));
    NOVA_CHECK(win2.refCount == 1 && win3.refCount == 0);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == priorGeneration);
    NOVA_CHECK(NovaAndroidState(kActive, &win3, 720, 1280) == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::StopCount() == priorStops);
    NOVA_CHECK(nova::test_stubs::CurrentRuntime() == priorRuntime);
    NOVA_CHECK(nova::test_stubs::LastSurfaceGeneration() == priorGeneration + 1);
    NOVA_CHECK(win2.refCount == 0 && win3.refCount == 1);
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 720, 100) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 719, 1279) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));
    NOVA_CHECK(HasLogContaining("\"frame\":4,\"width\":720,\"height\":1280,"));
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win3.refCount == 0);

    NOVA_CHECK(!HasLogContaining("NOVA_TICK_FAILURE"));

    // The armed Open error must still fire on an actual new application.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 640, 480) == AsInt(nova::Status::Failed));
    NOVA_CHECK(win1.refCount == 0);
    NOVA_CHECK(win2.refCount == 0);
    NOVA_CHECK(win3.refCount == 0);

    // Clean restart after failed recreation succeeds and stops with zero leaks.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win1, "/data/nova", 640, 480) == AsInt(nova::Status::Ok));
    NOVA_CHECK(win1.refCount == 1);
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win1.refCount == 0);
    NOVA_CHECK(win2.refCount == 0);
    NOVA_CHECK(win3.refCount == 0);
}

void CaseTickFailureDiagnostics() noexcept {
    using nova::test_stubs::TickFault;
    struct Scenario {
        TickFault fault;
        const char* stage;
        const char* details;
    };
    constexpr Scenario cases[] = {
        {TickFault::Before, "stage=no-report status=9", "hostFrame=0 frame=0 entered=0 closed=0"},
        {TickFault::Game, "stage=game status=9", "submitted=0 firstError=9"},
        {TickFault::Submit, "stage=submit status=9", "submitted=0 firstError=9"},
        {TickFault::Present, "stage=present status=9", "token=1 present=9 readback=0"},
        {TickFault::Readback, "stage=readback status=9", "token=1 present=0 readback=9"},
        {TickFault::Pixels, "stage=host-pixels status=5", "hostFrame=1 frame=1"},
        {TickFault::Both, "stage=present status=9", "token=1 present=9 readback=9"},
        {TickFault::Report, "stage=host-report status=9", "submitted=0 firstError=0"},
    };
    for (const auto& scenario : cases) {
        nova::test_stubs::Reset();
        ANativeWindow win{64, 64, 0};
        NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 64, 64) == AsInt(nova::Status::Ok));
        NOVA_CHECK(NovaAndroidState(kActive, &win, 64, 64) == AsInt(nova::Status::Ok));
        nova::test_stubs::SetNextTickPending();
        NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Pending));
        NOVA_CHECK(!HasLogContaining("NOVA_TICK_FAILURE"));
        nova::test_stubs::SetNextTickFault(scenario.fault);
        const auto expected = scenario.fault == TickFault::Pixels ? nova::Status::Stale : nova::Status::Failed;
        NOVA_CHECK(NovaAndroidTick() == AsInt(expected));
        NOVA_CHECK(CountLogsContaining("NOVA_TICK_FAILURE ") == 1);
        NOVA_CHECK(HasLogContaining(scenario.stage) && HasLogContaining(scenario.details));
        NOVA_CHECK(!HasLogContaining("\"event\":\"present\""));
        if (scenario.fault == TickFault::Readback) {
            NOVA_CHECK(HasLogContaining("hostFrame=0 frame=1 entered=1 closed=1 submitted=1 firstError=0"));
            NOVA_CHECK(HasLogContaining("gpuState=1 gpuError=0 gpuSubmitted=1 gpuPresented=1 device=1 submission=1"));
            nova::test_stubs::SetNextTickFault(TickFault::Before);
            NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Failed));
            NOVA_CHECK(CountLogsContaining("NOVA_TICK_FAILURE ") == 1);
        }
        NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
        NOVA_CHECK(win.refCount == 0);
    }
}

// Case 4: Multi-pump Pending stop/release cleanup semantics and post-stop guards.
void CaseStopReleaseCleanupPending() noexcept {
    nova::test_stubs::Reset();

    ANativeWindow win{1080, 2400, 0};
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));

    // Queue an undelivered Capture edge that stop must cancel & drain.
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 200, 300) == AsInt(nova::Status::Ok));
    const uint32_t receiptsBeforeStop = CountLogsContaining("\"event\":\"receipt\"");

    // Require 2 Pending stop pumps before Ok completion.
    nova::test_stubs::SetStopPendingCalls(2);

    // Pump 1: returns Pending, cancels input, retains window refcount == 1, no release log yet.
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Pending));
    NOVA_CHECK(win.refCount == 1);
    NOVA_CHECK(CountLogsContaining("\"event\":\"receipt\"") == receiptsBeforeStop + 1);
    NOVA_CHECK(!HasLogContaining("\"event\":\"release\""));

    // While stopping, State/Tick/Start return Invalid and Input returns Unavailable.
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 10, 10) == AsInt(nova::Status::Unavailable));
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(win.refCount == 1);

    // Pump 2: still Pending, window still held.
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Pending));
    NOVA_CHECK(win.refCount == 1);
    NOVA_CHECK(!HasLogContaining("\"event\":\"release\""));

    // Pump 3: completes cleanup, frees pixels, releases window, emits release log.
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
    NOVA_CHECK(HasLogContaining("\"event\":\"release\""));
    NOVA_CHECK(HasLogContaining("\"display\":false,\"state\":false"));
    NOVA_CHECK(HasLogContaining("\"sourceReferences\":0"));

    // Idempotent repeat stop does not double-release window or emit a second release log.
    const uint32_t releaseLogs = CountLogsContaining("\"event\":\"release\"");
    NOVA_CHECK(releaseLogs == 1);
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
    NOVA_CHECK(CountLogsContaining("\"event\":\"release\"") == 1);

    // Bug (a) contract: NovaAndroidStop() resets stopping/stopError/active/lost/frame/read,
    // allowing same-process Activity restart (NovaAndroidStart -> State -> Input -> Tick -> Stop).
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 1);
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 540, 1200) == AsInt(nova::Status::Ok));
    // Tick verifies frame was reset to 0 so new runtime's frameId == 1 matches g_host.frame + 1.
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
    NOVA_CHECK(CountLogsContaining("\"event\":\"release\"") == 2);

    // A release error is retryable while the runtime still owns the display.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Ok));
    nova::test_stubs::FailNextRelease();
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Pending));
    NOVA_CHECK(win.refCount == 1 && CountLogsContaining("\"event\":\"release\"") == 2);
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Conflict));
    NOVA_CHECK(win.refCount == 0 && CountLogsContaining("\"event\":\"release\"") == 3);
}

// Case 5: Stop when runtime is already in Stopping && stopRequested (StopInput branch).
void CaseStopWhileRuntimeAlreadyStopping() noexcept {
    nova::test_stubs::Reset();

    ANativeWindow win{800, 600, 0};
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 800, 600) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kActive, &win, 800, 600) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 50, 50) == AsInt(nova::Status::Ok));

    // Simulate runtime transitioning to Stopping + stopRequested (e.g. failed callback).
    const nova::RuntimeToken rt = nova::test_stubs::CurrentRuntime();
    NOVA_CHECK(nova::RequestStop(rt) == nova::Status::Ok);
    nova::RuntimeInfo info{};
    NOVA_CHECK(nova::QueryRuntime(rt, info) == nova::Status::Ok);
    NOVA_CHECK(info.state == nova::RuntimeState::Stopping && info.stopRequested);

    // StopInput() must take the Stopping/stopRequested fast path (draining receipts
    // without failing via SetSuspended), complete cleanup, and release window.
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
    NOVA_CHECK(HasLogContaining("\"event\":\"release\""));
    NOVA_CHECK(HasLogContaining("\"status\":0"));

    // Verify clean restart after Stopping-path shutdown too.
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 800, 600) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidState(kActive, &win, 800, 600) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
}

// Case 6: Start failure rollback (entry mismatch & app::Open failure) drains Pending stop,
// frees pixels, releases window, and resets host state.
void CaseStartFailureCleanup() noexcept {
    nova::test_stubs::Reset();

    ANativeWindow win{1080, 2400, 0};

#if NOVA_LIBRARY_MANAGED
    // Managed build must reject null entry and failing entry without leaking ANativeWindow.
    NOVA_CHECK(NovaAndroidStart(nullptr, &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Incompatible));
    NOVA_CHECK(win.refCount == 0);
    NOVA_CHECK(NovaAndroidStart(reinterpret_cast<void*>(&FailingManagedEntry), &win, "/data/nova", 1080, 2400) ==
               AsInt(nova::Status::Incompatible));
    NOVA_CHECK(win.refCount == 0);
#else
    // Native no-VM build must reject non-null managed entry without leaking ANativeWindow.
    int dummyEntry = 0;
    NOVA_CHECK(NovaAndroidStart(&dummyEntry, &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Incompatible));
    NOVA_CHECK(win.refCount == 0);
#endif

    // Bug (c) contract: app::Open failure must drain app::Stop() across multiple Status::Pending
    // responses (3 Pending + 1 final Ok = 4 calls), free g_host.pixels, release window, and reset state.
    nova::test_stubs::SetNextOpenStatus(nova::Status::Failed);
    nova::test_stubs::SetStopPendingCalls(3);
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Failed));
    NOVA_CHECK(win.refCount == 0);
    NOVA_CHECK(nova::test_stubs::StopCount() == 4);

    // Attach can fail after a live runtime and display have borrowed the window.
    // Outlast the former 1024-pump limit and resume cleanup from the host.
    constexpr uint32_t kPending = 1025;
    const uint32_t before = nova::test_stubs::StopCount();
    nova::test_stubs::FailNextAttach();
    nova::test_stubs::SetStopPendingCalls(kPending);
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1080, 2400) == AsInt(nova::Status::Failed));
    const auto runtime = nova::test_stubs::CurrentRuntime();
    NOVA_CHECK(runtime != nova::RuntimeToken{} && win.refCount == 1);
    ANativeWindow other{640, 480, 0};
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &other, "/data/other", 640, 480) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(other.refCount == 0);
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1080, 2400) == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Invalid));
    NOVA_CHECK(NovaAndroidInput(kKindCapture, 1, 1, 1) == AsInt(nova::Status::Unavailable));
    const uint32_t drained = nova::test_stubs::StopCount() - before;
    NOVA_CHECK(drained < kPending);
    for (uint32_t i = drained; i < kPending; ++i) {
        NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Pending));
        NOVA_CHECK(nova::test_stubs::CurrentRuntime() == runtime && win.refCount == 1);
    }
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::CurrentRuntime() == nova::RuntimeToken{} && win.refCount == 0);
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(nova::test_stubs::StopCount() == before + kPending + 1);

    // Subsequent valid start (including fresh pixel buffer reservation at larger extent) succeeds!
    NOVA_CHECK(NovaAndroidStart(ValidEntryPtr(), &win, "/data/nova", 1440, 3200) == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 1);
    NOVA_CHECK(NovaAndroidState(kActive, &win, 1440, 3200) == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidTick() == AsInt(nova::Status::Ok));
    NOVA_CHECK(NovaAndroidStop() == AsInt(nova::Status::Ok));
    NOVA_CHECK(win.refCount == 0);
}

#if !NOVA_LIBRARY_MANAGED
// Case 7: NativeActivity lifecycle, asset extraction, pointer ID filtering, and deferred stop.
void CaseNativeActivityLifecycleAndInput(const char* tempDir) noexcept {
    nova::test_stubs::Reset();

    ANativeActivityCallbacks callbacks{};
    AAssetManager assetMgr{};
    ANativeActivity activity{};
    activity.callbacks = &callbacks;
    activity.assetManager = &assetMgr;
    activity.internalDataPath = tempDir;

    ANativeActivity_onCreate(&activity, nullptr, 0);
    NOVA_CHECK(activity.instance != nullptr);
    NOVA_CHECK(callbacks.onStart != nullptr);
    NOVA_CHECK(callbacks.onResume != nullptr);
    NOVA_CHECK(callbacks.onPause != nullptr);
    NOVA_CHECK(callbacks.onStop != nullptr);
    NOVA_CHECK(callbacks.onDestroy != nullptr);
    NOVA_CHECK(callbacks.onWindowFocusChanged != nullptr);
    NOVA_CHECK(callbacks.onNativeWindowCreated != nullptr);
    NOVA_CHECK(callbacks.onNativeWindowResized != nullptr);
    NOVA_CHECK(callbacks.onNativeWindowDestroyed != nullptr);
    NOVA_CHECK(callbacks.onInputQueueCreated != nullptr);
    NOVA_CHECK(callbacks.onInputQueueDestroyed != nullptr);

    ANativeWindow win{1080, 2400, 0};
    AInputQueue queue{};
    callbacks.onInputQueueCreated(&activity, &queue);
    NOVA_CHECK(queue.callback != nullptr);

    // Standard Android activity startup sequence.
    callbacks.onStart(&activity);
    callbacks.onResume(&activity);
    callbacks.onNativeWindowCreated(&activity, &win);
    NOVA_CHECK(win.refCount == 1);
    NOVA_CHECK(assetMgr.openedCount == 8); // 4 files in p/ + 4 files in q/
    callbacks.onWindowFocusChanged(&activity, 1);
    NOVA_CHECK(nova::test_stubs::FrameCallbacks() == 1);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(nova::test_stubs::FrameCallbacks() == 1);
    NOVA_CHECK(CountLogsContaining("\"event\":\"present\"") == 1);

    const nova::RuntimeToken rt = nova::test_stubs::CurrentRuntime();
    nova::InputState st{};
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.focused && !st.suspended);
    const uint64_t genStart = st.generation;

    // 1. Primary pointer DOWN (pid=7) queues a capture (handled=1).
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 7, 540.0f, 1200.0f);
    // 2. Secondary pointer DOWN while pointerDown -> ignored (handled=0).
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 9, 100.0f, 100.0f);
    // 3. Non-matching pointer POINTER_UP (pid=9 != 7) -> ignored (handled=0).
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_POINTER_UP, 9, 100.0f, 100.0f);
    // 4. Matching pointer UP (pid=7) queues a release (handled=1).
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 7, 540.0f, 1200.0f);
    queue.callback(0, 0, queue.callbackData);

    NOVA_CHECK(CountLogsContaining("\"event\":\"present\"") == 1);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(CountLogsContaining("\"event\":\"present\"") == 2);
    NOVA_CHECK(CountLogsContaining("\"event\":\"receipt\"") == 2);

    NOVA_CHECK(queue.finishedCount == 4);
    NOVA_CHECK(queue.handledFlags[0] == 1);
    NOVA_CHECK(queue.handledFlags[1] == 0);
    NOVA_CHECK(queue.handledFlags[2] == 0);
    NOVA_CHECK(queue.handledFlags[3] == 1);

    // 5. ACTION_DOWN (pid=3) followed by ACTION_CANCEL -> triggers SyncState(..., cancel=true),
    //    bumping generation and clearing pointerDown.
    queue.finishedCount = 0;
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 3, 200.0f, 300.0f);
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_CANCEL, 3, 200.0f, 300.0f);
    // 6. Redundant ACTION_CANCEL when !pointerDown -> ignored (handled=0).
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_CANCEL, 3, 200.0f, 300.0f);
    queue.callback(0, 0, queue.callbackData);

    NOVA_CHECK(queue.finishedCount == 3);
    NOVA_CHECK(queue.handledFlags[0] == 1);
    NOVA_CHECK(queue.handledFlags[1] == 1);
    NOVA_CHECK(queue.handledFlags[2] == 0);

    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok);
    NOVA_CHECK(st.generation == genStart + 1);
    NOVA_CHECK(st.captured == 0);

    // Resize via OnNativeWindowResized.
    win.width = 2400;
    win.height = 1080;
    callbacks.onNativeWindowResized(&activity, &win);
    NOVA_CHECK(nova::test_stubs::ResizeCount() == 1);

    // A posted callback for the previous window must be ignored. A Pending
    // restore is retried on the new window before any game frame is dispatched.
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(CountLogsContaining("\"event\":\"present\"") == 3);
    callbacks.onPause(&activity);
    callbacks.onStop(&activity);
    callbacks.onNativeWindowDestroyed(&activity, &win);
    ANativeWindow replacement{1080, 2400, 0};
    callbacks.onStart(&activity);
    callbacks.onResume(&activity);
    nova::test_stubs::SetNextRecoverStatus(nova::Status::Pending);
    callbacks.onNativeWindowCreated(&activity, &replacement);
    NOVA_CHECK(nova::test_stubs::FrameCallbacks() == 2);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(CountLogsContaining("\"event\":\"present\"") == 3);
    NOVA_CHECK(win.refCount == 1 && replacement.refCount == 0);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(nova::test_stubs::FrameCallbacks() == 1);
    NOVA_CHECK(win.refCount == 0 && replacement.refCount == 1);
    NOVA_CHECK(CountLogsContaining("\"event\":\"present\"") == 4);
    NOVA_CHECK(nova::test_stubs::CurrentRuntime() == rt);

    // A healthy Pending keeps the current gesture alive until its real UP.
    queue.finishedCount = 0;
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 5, 11.0f, 12.0f);
    queue.callback(0, 0, queue.callbackData);
    nova::test_stubs::SetNextTickPending();
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 5, 11.0f, 12.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.finishedCount == 2 && queue.handledFlags[0] == 1 && queue.handledFlags[1] == 1);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(activity.finished == 0);

    // GPU loss cancels capture whether the frame was consumed or never began.
    // Send UP before retrying the state to expose attempts to release twice.
    for (unsigned closed = 0; closed != 2; ++closed) {
        queue.finishedCount = 0;
        nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 7, 5.0f, 6.0f);
        queue.callback(0, 0, queue.callbackData);
        nova::test_stubs::SetNextTickLoss(closed != 0);
        NOVA_CHECK(nova::test_stubs::RunFrameCallback());
        NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok && st.suspended && !st.captured);
        nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 7, 5.0f, 6.0f);
        queue.callback(0, 0, queue.callbackData);
        NOVA_CHECK(queue.finishedCount == 2 && queue.handledFlags[0] == 1 && queue.handledFlags[1] == 0);
        NOVA_CHECK(activity.finished == 0);
        NOVA_CHECK(nova::test_stubs::RunFrameCallback());
        NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok && !st.suspended && st.focused);
        NOVA_CHECK(nova::test_stubs::CurrentRuntime() == rt && activity.finished == 0);
    }

    // One free slot admits DOWN but defers UP until Tick has drained all receipts.
    const uint32_t receipts = CountLogsContaining("\"event\":\"receipt\"");
    for (uint32_t i = 0; i < nova::kInputCapacity - 1; ++i) {
        NOVA_CHECK(NovaAndroidInput((i % 2) ? kKindRelease : kKindPress, 0, 0, 0) == AsInt(nova::Status::Ok));
    }
    queue.finishedCount = 0;
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_DOWN, 1, 0.0f, 0.0f);
    nova::test_stubs::PushMotionEvent(queue, AMOTION_EVENT_ACTION_UP, 1, -4.0f, 28.0f);
    queue.callback(0, 0, queue.callbackData);
    NOVA_CHECK(queue.finishedCount == 2 && queue.handledFlags[0] == 1 && queue.handledFlags[1] == 1);
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok && st.captured);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(nova::QueryInput(rt, st) == nova::Status::Ok && !st.captured);
    NOVA_CHECK(CountLogsContaining("\"event\":\"receipt\"") == receipts + nova::kInputCapacity);
    const auto down = nova::test_stubs::RoutedEdge(nova::kInputCapacity - 1);
    NOVA_CHECK(down.kind == nova::InputKind::Capture && down.hasPosition && down.x == 0 && down.y == 0);
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    const auto up = nova::test_stubs::RoutedEdge(0);
    NOVA_CHECK(up.kind == nova::InputKind::Uncapture && up.hasPosition && up.x == -4 && up.y == 28);
    NOVA_CHECK(CountLogsContaining("\"event\":\"receipt\"") == receipts + nova::kInputCapacity + 1);
    NOVA_CHECK(activity.finished == 0);

    // Pause -> Stop -> NativeWindowDestroyed -> InputQueueDestroyed -> Destroy.
    callbacks.onPause(&activity);
    callbacks.onStop(&activity);
    callbacks.onNativeWindowDestroyed(&activity, &replacement);
    callbacks.onInputQueueDestroyed(&activity, &queue);
    NOVA_CHECK(queue.callback == nullptr);

    nova::test_stubs::SetStopPendingCalls(3);
    callbacks.onDestroy(&activity);
    NOVA_CHECK(activity.instance == nullptr);
    NOVA_CHECK(win.refCount == 0 && replacement.refCount == 1);
    NOVA_CHECK(activity.finished == 0);
    NOVA_CHECK(nova::test_stubs::StopCount() == 1);
    // The stale gameplay callback cannot touch the destroyed Activity.
    const uint32_t finalLogCount = nova::test_stubs::LogCount();
    NOVA_CHECK(nova::test_stubs::RunFrameCallback());
    NOVA_CHECK(nova::test_stubs::LogCount() == finalLogCount);
    for (uint32_t attempt = 2; attempt <= 4; ++attempt) {
        NOVA_CHECK(nova::test_stubs::FrameCallbacks() == 1);
        NOVA_CHECK(nova::test_stubs::RunFrameCallback());
        NOVA_CHECK(nova::test_stubs::StopCount() == attempt);
        NOVA_CHECK(replacement.refCount == (attempt == 4 ? 0 : 1));
    }
    NOVA_CHECK(nova::test_stubs::FrameCallbacks() == 0);
    NOVA_CHECK(win.refCount == 0 && replacement.refCount == 0);
    NOVA_CHECK(HasLogContaining("\"event\":\"release\""));
}
#endif

#endif // NOVA_ANDROID_CONTRACT_HARNESS

} // namespace
} // namespace nova::android_contracts

int main(int argc, char** argv) {
    using namespace nova::android_contracts;

    const char* selected = (argc >= 2) ? argv[1] : "pure";
    if (strcmp(selected, "pure") == 0) {
        RunPureContractSuite();
    }
#if defined(NOVA_ANDROID_CONTRACT_HARNESS)
    else if (strcmp(selected, "bitmask_matrix") == 0) {
        CaseBitmaskMatrix();
    } else if (strcmp(selected, "pointer_capture_cancel") == 0) {
        CasePointerCaptureCancelGenerations();
    } else if (strcmp(selected, "viewport_bounds") == 0) {
        CaseViewportBoundsAndSurfaceTransitions();
    } else if (strcmp(selected, "tick_failure") == 0) {
        CaseTickFailureDiagnostics();
    } else if (strcmp(selected, "stop_release_pending") == 0) {
        CaseStopReleaseCleanupPending();
    } else if (strcmp(selected, "stop_already_stopping") == 0) {
        CaseStopWhileRuntimeAlreadyStopping();
    } else if (strcmp(selected, "start_failure_cleanup") == 0) {
        CaseStartFailureCleanup();
    }
#if !NOVA_LIBRARY_MANAGED
    else if (strcmp(selected, "native_activity") == 0) {
        const char* tempDir = (argc >= 3) ? argv[2] : ".";
        CaseNativeActivityLifecycleAndInput(tempDir);
    }
#endif
#endif
    else {
        fprintf(stderr, "Unknown test case: %s\n", selected);
        return 2;
    }

    printf("CASE %s: assertions=%u failures=%u\n", selected, g_ctx.assertions, g_ctx.failures);
    return g_ctx.failures == 0 ? 0 : 1;
}
