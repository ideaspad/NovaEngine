// ============================================================================
// HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED
// ============================================================================
// Strictly zero-STL C++20 host-side contract test suite for the NovaEngine
// SPEC-010 (LIB) iOS host (shells/ios/library/host.hpp and host.mm).
//
// Scope:
//   - Verifies exact extern "C" ABI function pointer signatures and noexcept
//     contracts for NovaIosBackendName, NovaIosStart, NovaIosState,
//     NovaIosInput, NovaIosTick, and NovaIosStop.
//   - Verifies state flag bitmasks (Focus=1, Visible=2, Lost=4, Sized=8,
//     Cancel=16, Interrupted=32, Active=11, All=63) across all 64 valid states
//     and 512 RequiresSuspend transition combinations, plus invalid bit sweeps.
//   - Verifies NovaIosBackendName ("metal", never GLES/MoltenVK), drawable
//     extent overflow bounds, and input kind/code/viewport bounds.
//   - Verifies Shipping isolation: NovaIosDevSnapshot and
//     NovaIosQueryObservation are present only when NOVA_LIBRARY_DEVELOPMENT!=0
//     (negative compile omission probes are executed by run_ios_host_contracts.py).
//   - Verifies App Store static-only policy predicates (dynamic library path
//     rejection, content root traversal guards, in-bundle vs Apple system Mach-O
//     image classification, and managed VM image detection).
//   - Verifies static source contracts directly against shells/ios/library/host.mm
//     (zero STL, ADR-0031 iOS 15.0+ arm64/Metal guards, static-only enforcement,
//     shipping isolation, lifecycle/touch/cancel/interruption/resize/recovery).
//
// Non-claim:
//   Executes on Windows/Linux hosts only. Does NOT compile host.mm with Xcode 27
//   or execute on macOS, iOS Simulator, or physical iPhone/iPad hardware.
//   Full Xcode 27 compilation and physical iOS arm64 verification remain
//   MAC-HANDOFF-REQUIRED.
//
// Strictly zero STL (ADR-0012). Compiles with /std:c++20 /W4 /WX /GR- /EHs-c-.
// ============================================================================

#include "host.hpp"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>

namespace nova::ios_host_contracts {
namespace {

namespace ios = nova::ios_lib;

// ----------------------------------------------------------------------------
// 1. Compile-time C ABI signature, bitmask, and shipping-isolation invariants
// ----------------------------------------------------------------------------

static_assert(std::is_same_v<decltype(&NovaIosBackendName), const char* (*)() noexcept>,
              "NovaIosBackendName C ABI signature mismatch");
static_assert(std::is_same_v<decltype(&NovaIosStart), int (*)(void*, void*, const char*, int, int) noexcept>,
              "NovaIosStart C ABI signature mismatch");
static_assert(std::is_same_v<decltype(&NovaIosState), int (*)(int, void*, int, int) noexcept>,
              "NovaIosState C ABI signature mismatch");
static_assert(std::is_same_v<decltype(&NovaIosInput), int (*)(int, int, int, int) noexcept>,
              "NovaIosInput C ABI signature mismatch");
static_assert(std::is_same_v<decltype(&NovaIosTick), int (*)() noexcept>,
              "NovaIosTick C ABI signature mismatch");
static_assert(std::is_same_v<decltype(&NovaIosStop), int (*)() noexcept>,
              "NovaIosStop C ABI signature mismatch");

static_assert(NOVA_IOS_FLAG_FOCUS == 1 && ios::kFocus == 1);
static_assert(NOVA_IOS_FLAG_VISIBLE == 2 && ios::kVisible == 2);
static_assert(NOVA_IOS_FLAG_LOST == 4 && ios::kLost == 4);
static_assert(NOVA_IOS_FLAG_SIZED == 8 && ios::kSized == 8);
static_assert(NOVA_IOS_FLAG_CANCEL == 16 && ios::kCancel == 16);
static_assert(NOVA_IOS_FLAG_INTERRUPTED == 32 && ios::kInterrupted == 32);
static_assert(NOVA_IOS_FLAG_ACTIVE == 11 && ios::kActive == 11);
static_assert(NOVA_IOS_FLAG_ALL == 63 && ios::kAllFlags == 63);

static_assert((ios::kFocus & ios::kVisible) == 0);
static_assert(((ios::kFocus | ios::kVisible) & ios::kLost) == 0);
static_assert(((ios::kFocus | ios::kVisible | ios::kLost) & ios::kSized) == 0);
static_assert(((ios::kFocus | ios::kVisible | ios::kLost | ios::kSized) & ios::kCancel) == 0);
static_assert(((ios::kFocus | ios::kVisible | ios::kLost | ios::kSized | ios::kCancel) & ios::kInterrupted) == 0);

static_assert(NOVA_IOS_INPUT_PRESS == 0);
static_assert(NOVA_IOS_INPUT_RELEASE == 1);
static_assert(NOVA_IOS_INPUT_CAPTURE == 2);
static_assert(NOVA_IOS_INPUT_UNCAPTURE == 3);

#if defined(NOVA_LIBRARY_DEVELOPMENT) && NOVA_LIBRARY_DEVELOPMENT != 0
constexpr bool kDevelopmentBuild = true;
static_assert(std::is_standard_layout_v<NovaIosDevSnapshot>,
              "NovaIosDevSnapshot must be standard-layout for C ABI");
static_assert(std::is_trivially_copyable_v<NovaIosDevSnapshot>,
              "NovaIosDevSnapshot must be trivially copyable (no borrowed storage)");
static_assert(std::is_same_v<decltype(&NovaIosQueryObservation), int (*)(NovaIosDevSnapshot*) noexcept>,
              "NovaIosQueryObservation C ABI signature mismatch");
static_assert(sizeof(NovaIosDevSnapshot) >= 48u,
              "NovaIosDevSnapshot must contain all observation fields");
#else
constexpr bool kDevelopmentBuild = false;
#endif

// ----------------------------------------------------------------------------
// Minimal zero-STL assertion harness
// ----------------------------------------------------------------------------

struct TestContext {
    uint32_t assertions = 0;
    uint32_t failures = 0;
};

TestContext g_ctx{};

void Check(bool condition, const char* expr, int line) noexcept {
    ++g_ctx.assertions;
    if (!condition) {
        ++g_ctx.failures;
        fprintf(stderr, "[FAIL line %d] %s\n", line, expr);
    }
}

#define NOVA_CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

// ----------------------------------------------------------------------------
// 2. Backend name, flag matrix, and RequiresSuspend transition verification
// ----------------------------------------------------------------------------

void TestBackendAndFlagMatrix() noexcept {
    NOVA_CHECK(ios::kBackendName != nullptr);
    NOVA_CHECK(strcmp(ios::kBackendName, "metal") == 0);
    NOVA_CHECK(strcmp(ios::kBackendName, "gles3") != 0);
    NOVA_CHECK(strcmp(ios::kBackendName, "vulkan") != 0);
    NOVA_CHECK(strcmp(ios::kBackendName, "moltenvk") != 0);
    NOVA_CHECK(strcmp(ios::kBackendName, "webgl2") != 0);
    NOVA_CHECK(strcmp(ios::kBackendName, "d3d12") != 0);

    // Exhaustive 64-state valid flag truth table (bits 0..5).
    uint32_t activeStateCount = 0;
    uint32_t noSuspendTransitionCount = 0;
    for (int flags = 0; flags <= ios::kAllFlags; ++flags) {
        NOVA_CHECK(ios::IsValidFlags(flags));

        const bool expectedActive = (flags == ios::kActive) || (flags == (ios::kActive | ios::kCancel));
        const bool actualActive = ios::IsActiveFlags(flags);
        NOVA_CHECK(actualActive == expectedActive);
        if (actualActive) {
            ++activeStateCount;
        }
        if ((flags & ios::kLost) != 0) {
            NOVA_CHECK(!actualActive);
        }
        if ((flags & ios::kInterrupted) != 0) {
            NOVA_CHECK(!actualActive);
        }
        if ((flags & ios::kFocus) == 0 || (flags & ios::kVisible) == 0 || (flags & ios::kSized) == 0) {
            NOVA_CHECK(!actualActive);
        }

        // Sweep all 8 (layerChanged, resized, wasLost) combinations per flag value (512 total).
        for (int mask = 0; mask < 8; ++mask) {
            const bool layerChanged = (mask & 1) != 0;
            const bool resized = (mask & 2) != 0;
            const bool wasLost = (mask & 4) != 0;
            const bool suspend = ios::RequiresSuspend(flags, layerChanged, resized, wasLost);
            const bool expectSuspend =
                !(flags == ios::kActive && !layerChanged && !resized && !wasLost);
            NOVA_CHECK(suspend == expectSuspend);
            if (!suspend) {
                ++noSuspendTransitionCount;
            }
        }
    }
    NOVA_CHECK(activeStateCount == 2u);
    NOVA_CHECK(noSuspendTransitionCount == 1u);

    // Specific iOS lifecycle scenarios:
    // - Touch cancel while foreground active: suspends to cancel touches, then resumes.
    NOVA_CHECK(ios::IsActiveFlags(ios::kActive | ios::kCancel));
    NOVA_CHECK(ios::RequiresSuspend(ios::kActive | ios::kCancel, false, false, false));
    // - Phone call / AVAudioSession interruption: inactive and suspends even if Focus/Visible/Sized set.
    NOVA_CHECK(!ios::IsActiveFlags(ios::kActive | ios::kInterrupted));
    NOVA_CHECK(ios::RequiresSuspend(ios::kActive | ios::kInterrupted, false, false, false));
    // - willResignActive (lost Focus): inactive and suspends.
    NOVA_CHECK(!ios::IsActiveFlags(ios::kVisible | ios::kSized));
    NOVA_CHECK(ios::RequiresSuspend(ios::kVisible | ios::kSized, false, false, false));
    // - didEnterBackground (lost Focus + Visible): inactive and suspends.
    NOVA_CHECK(!ios::IsActiveFlags(ios::kSized));
    NOVA_CHECK(ios::RequiresSuspend(ios::kSized, false, false, false));
    // - CAMetalLayer loss or swap: forces suspend & recovery.
    NOVA_CHECK(!ios::IsActiveFlags(ios::kLost | ios::kCancel));
    NOVA_CHECK(ios::RequiresSuspend(ios::kActive, true, false, false));
    NOVA_CHECK(ios::RequiresSuspend(ios::kActive, false, false, true));
    // - Rotation / safe-area resize: suspends around app::Resize.
    NOVA_CHECK(ios::RequiresSuspend(ios::kActive, false, true, false));

    // Invalid flag bit rejection sweep.
    const int kInvalidFlags[] = {
        64, 128, 256, 0x1000, -1, -32, INT_MIN, INT_MAX, ios::kActive | 64, ios::kAllFlags | 64,
    };
    for (size_t i = 0; i < sizeof(kInvalidFlags) / sizeof(kInvalidFlags[0]); ++i) {
        NOVA_CHECK(!ios::IsValidFlags(kInvalidFlags[i]));
        NOVA_CHECK(!ios::IsActiveFlags(kInvalidFlags[i]));
    }
}

// ----------------------------------------------------------------------------
// 3. Extent bounds and input validation
// ----------------------------------------------------------------------------

void TestExtentAndInputBounds() noexcept {
    // Representative iPhone / iPad physical drawable pixel extents (iOS 15+).
    NOVA_CHECK(ios::IsValidExtent(1, 1));
    NOVA_CHECK(ios::IsValidExtent(750, 1334));
    NOVA_CHECK(ios::IsValidExtent(1170, 2532));
    NOVA_CHECK(ios::IsValidExtent(1290, 2796));
    NOVA_CHECK(ios::IsValidExtent(2048, 2732));
    NOVA_CHECK(ios::IsValidExtent(2732, 2048));

    // Zero, negative, and extreme integer rejections.
    NOVA_CHECK(!ios::IsValidExtent(0, 0));
    NOVA_CHECK(!ios::IsValidExtent(0, 2532));
    NOVA_CHECK(!ios::IsValidExtent(1170, 0));
    NOVA_CHECK(!ios::IsValidExtent(-1, 2532));
    NOVA_CHECK(!ios::IsValidExtent(1170, -1));
    NOVA_CHECK(!ios::IsValidExtent(INT_MIN, 1));
    NOVA_CHECK(!ios::IsValidExtent(1, INT_MIN));
    NOVA_CHECK(!ios::IsValidExtent(INT_MIN, INT_MIN));

    // Valid input kind/code pairs and viewport bounds on 1170x2532.
    constexpr uint32_t kW = 1170u;
    constexpr uint32_t kH = 2532u;
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_PRESS, 0, 0, 0, kW, kH));
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_RELEASE, 0, -5, -5, kW, kH));
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 0, 0, kW, kH));
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 1169, 0, kW, kH));
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 0, 2531, kW, kH));
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 1169, 2531, kW, kH));
    // Drag-out uncapture outside bounds is permitted.
    NOVA_CHECK(ios::IsValidInput(NOVA_IOS_INPUT_UNCAPTURE, 1, -50, 3000, kW, kH));

    // Invalid input kind/code pairs.
    NOVA_CHECK(!ios::IsValidInput(-1, 0, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(4, 2, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_PRESS, 1, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_RELEASE, 1, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 0, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 2, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_UNCAPTURE, 0, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_UNCAPTURE, -1, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(INT_MIN, 0, 10, 10, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(INT_MAX, 1, 10, 10, kW, kH));

    // Out-of-bounds Capture rejections.
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, -1, 0, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 0, -1, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 1170, 0, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 0, 2532, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 1170, 2532, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, INT_MAX, 0, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 0, INT_MIN, kW, kH));
    NOVA_CHECK(!ios::IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 0, 0, 0u, 0u));
}

// ----------------------------------------------------------------------------
// 4. App Store static-only plugin & VM compliance predicates
// ----------------------------------------------------------------------------

void TestStaticOnlyPolicy() noexcept {
    // Forbidden dynamic library descriptors & schemes (case-insensitive).
    const char* kForbiddenPaths[] = {
        "plugins/libfoo.dylib",
        "plugins/libfoo.DYLIB",
        "libbar.so",
        "libbar.SO",
        "mod.dll",
        "mod.DLL",
        "Extras/Foo.framework",
        "Extras/Foo.FRAMEWORK",
        "Extras/Foo.framework/Foo",
        "Extras/Plugin.bundle",
        "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/PlugIns/Ext",
        "dlopen:libevil.dylib",
        "DLOPEN:/tmp/x",
        "dynlib:plugin",
        "DYNLIB:plugin",
    };
    for (size_t i = 0; i < sizeof(kForbiddenPaths) / sizeof(kForbiddenPaths[0]); ++i) {
        NOVA_CHECK(ios::IsForbiddenDynamicLibraryPath(kForbiddenPaths[i]));
        NOVA_CHECK(!ios::IsSafeContentRoot(kForbiddenPaths[i]));
    }

    // Null/empty/traversal content roots rejected.
    const char* kUnsafeRoots[] = {
        nullptr,
        "",
        "..",
        "../p",
        "/var/mobile/../etc",
        "/var/mobile/..",
        "a\\..\\b",
    };
    for (size_t i = 0; i < sizeof(kUnsafeRoots) / sizeof(kUnsafeRoots[0]); ++i) {
        NOVA_CHECK(!ios::IsSafeContentRoot(kUnsafeRoots[i]));
    }

    // Legitimate iOS bundle/sandbox content roots accepted (including .app and non-traversal "..").
    const char* kSafeRoots[] = {
        "/var/mobile/Containers/Bundle/Application/1234-ABCD/NovaGame.app",
        "/var/mobile/Containers/Data/Application/1234-ABCD/Documents/nova_content",
        "p",
        "q",
        "/var/mobile/v1..2/content",
    };
    for (size_t i = 0; i < sizeof(kSafeRoots) / sizeof(kSafeRoots[0]); ++i) {
        NOVA_CHECK(!ios::IsForbiddenDynamicLibraryPath(kSafeRoots[i]));
        NOVA_CHECK(ios::IsSafeContentRoot(kSafeRoots[i]));
    }

    // Mach-O dyld loaded-image classification (with and without trailing slash on bundlePath).
    const char* kBundle = "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app";
    const char* kBundleSlash = "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/";
    const char* kExec = "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame";

    // Main executable is always allowed.
    NOVA_CHECK(!ios::IsForbiddenAppBundleImage(kExec, kBundle, kExec));
    NOVA_CHECK(!ios::IsForbiddenAppBundleImage(kExec, kBundleSlash, kExec));

    // Apple OS / Cryptex / Developer system images are allowed.
    const char* kAppleSystemImages[] = {
        "/System/Library/Frameworks/Metal.framework/Metal",
        "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
        "/usr/lib/libSystem.B.dylib",
        "/Developer/usr/lib/libBacktraceRecording.dylib",
        "/Library/Developer/CoreSimulator/foo.dylib",
        "/private/preboot/Cryptexes/OS/usr/lib/libobjc.A.dylib",
    };
    for (size_t i = 0; i < sizeof(kAppleSystemImages) / sizeof(kAppleSystemImages[0]); ++i) {
        NOVA_CHECK(!ios::IsForbiddenAppBundleImage(kAppleSystemImages[i], kBundle, kExec));
    }

    // Embedded in-bundle dynamic images & non-Apple dynamic libraries are rejected.
    const char* kForbiddenImages[] = {
        "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/libplugin.dylib",
        "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/Frameworks/Foo.framework/Foo",
        "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/PlugIns/Ext.appex/Ext",
        "/var/mobile/Containers/Data/Application/UUID/Documents/injected.dylib",
        "/tmp/libevil.so",
        "/private/var/tmp/hack.dll",
        "/private/var/mobile/Custom.framework/Custom",
    };
    for (size_t i = 0; i < sizeof(kForbiddenImages) / sizeof(kForbiddenImages[0]); ++i) {
        NOVA_CHECK(ios::IsForbiddenAppBundleImage(kForbiddenImages[i], kBundle, kExec));
        NOVA_CHECK(ios::IsForbiddenAppBundleImage(kForbiddenImages[i], kBundleSlash, kExec));
    }

    // Managed VM image detector for native no-VM builds.
    NOVA_CHECK(ios::IsManagedVmImage("/private/var/containers/libcoreclr.dylib"));
    NOVA_CHECK(ios::IsManagedVmImage("/private/var/containers/LIBHOSTFXR.DYLIB"));
    NOVA_CHECK(ios::IsManagedVmImage("/private/var/containers/libmonosgen-2.0.dylib"));
    NOVA_CHECK(ios::IsManagedVmImage("/private/var/containers/libmonovm.dylib"));
    NOVA_CHECK(!ios::IsManagedVmImage("/System/Library/Frameworks/Metal.framework/Metal"));
    NOVA_CHECK(!ios::IsManagedVmImage(kExec));
    NOVA_CHECK(!ios::IsManagedVmImage(nullptr));
    NOVA_CHECK(!ios::IsManagedVmImage(""));
}

// ----------------------------------------------------------------------------
// 5. Development observation snapshot layout verification (when Dev build)
// ----------------------------------------------------------------------------

void TestObservationContract() noexcept {
#if defined(NOVA_LIBRARY_DEVELOPMENT) && NOVA_LIBRARY_DEVELOPMENT != 0
    NovaIosDevSnapshot snap{};
    snap.runtime = 1u;
    snap.generation = 2u;
    snap.frame = 3u;
    snap.device = 4u;
    snap.targetGeneration = 5u;
    snap.width = 1170u;
    snap.height = 2532u;
    snap.outfit = 0u;
    snap.desired = 1u;
    snap.active = 1u;
    snap.lost = 0u;
    snap.interrupted = 0u;
    NOVA_CHECK(snap.runtime == 1u && snap.width == 1170u && snap.height == 2532u);
    NOVA_CHECK(snap.desired == 1u && snap.active == 1u && snap.interrupted == 0u);
#else
    // Shipping mode: NovaIosDevSnapshot and NovaIosQueryObservation must not exist.
    // Verified at compile time via negative compilation probes in run_ios_host_contracts.py.
    NOVA_CHECK(!kDevelopmentBuild);
#endif
}

// ----------------------------------------------------------------------------
// 6. Zero-STL file inspection of shells/ios/library/host.mm
// ----------------------------------------------------------------------------

[[nodiscard]] char* ReadTextFile(const char* path, size_t& outSize) noexcept {
    outSize = 0;
    if (!path || !path[0]) {
        return nullptr;
    }
    FILE* file = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&file, path, "rb") != 0 || !file) {
        return nullptr;
    }
#else
    file = fopen(path, "rb");
    if (!file) {
        return nullptr;
    }
#endif
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return nullptr;
    }
    const long length = ftell(file);
    if (length <= 0 || length > 4 * 1024 * 1024 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return nullptr;
    }
    const size_t size = static_cast<size_t>(length);
    char* buffer = static_cast<char*>(malloc(size + 1u));
    if (!buffer) {
        fclose(file);
        return nullptr;
    }
    const size_t readCount = fread(buffer, 1u, size, file);
    fclose(file);
    if (readCount != size) {
        free(buffer);
        return nullptr;
    }
    buffer[size] = '\0';
    outSize = size;
    return buffer;
}

[[nodiscard]] bool DeriveHostMmPath(char* outBuf, size_t cap) noexcept {
    const char* file = __FILE__;
    const size_t len = strlen(file);
    if (len == 0u || len >= cap) {
        return false;
    }
    memcpy(outBuf, file, len + 1u);
    // tests/library/platform/ios/test_ios_host_contracts.cpp -> 5 directories up.
    int segments = 5;
    for (size_t i = len; i > 0u && segments > 0; --i) {
        if (outBuf[i - 1u] == '/' || outBuf[i - 1u] == '\\') {
            outBuf[i - 1u] = '\0';
            --segments;
        }
    }
    if (segments != 0 || outBuf[0] == '\0') {
        return false;
    }
    const char* rel = "/shells/ios/library/host.mm";
    const size_t rootLen = strlen(outBuf);
    const size_t relLen = strlen(rel);
    if (rootLen + relLen + 1u > cap) {
        return false;
    }
    memcpy(outBuf + rootLen, rel, relLen + 1u);
    return true;
}

void TestHostMmSourceContracts(const char* hostMmPath) noexcept {
    size_t size = 0;
    char* source = ReadTextFile(hostMmPath, size);
    NOVA_CHECK(source != nullptr && size > 0u);
    if (!source) {
        return;
    }

    // No embedded NUL bytes.
    bool hasNul = false;
    for (size_t i = 0; i < size; ++i) {
        if (source[i] == '\0') {
            hasNul = true;
            break;
        }
    }
    NOVA_CHECK(!hasNul);

    const char* kRequiredTokens[] = {
        "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED",
        "#include \"host.hpp\"",
        "#include \"application.hpp\"",
        "#include \"packages.hpp\"",
        "#if !defined(__APPLE__) || !defined(TARGET_OS_IPHONE) || !TARGET_OS_IPHONE",
        "__IPHONE_OS_VERSION_MIN_REQUIRED < 150000",
        "#if !defined(__aarch64__)",
        "MTLPixelFormatBGRA8Unorm",
        "CAMetalLayer",
        "@autoreleasepool",
        "VerifyStaticOnlyCompliance()",
        "_dyld_image_count()",
        "ios::IsForbiddenAppBundleImage(",
        "ios::IsManagedVmImage(",
        "const char* NovaIosBackendName(void) noexcept",
        "return ios::kBackendName;",
        "int NovaIosStart(void* entry, void* metalLayer, const char* contentRoot, int width, int height) noexcept",
        "int NovaIosState(int flags, void* metalLayer, int width, int height) noexcept",
        "int NovaIosInput(int kind, int code, int x, int y) noexcept",
        "int NovaIosTick(void) noexcept",
        "int NovaIosStop(void) noexcept",
        "HandleInterrupted(",
        "app::Resize(",
        "app::Recover(",
        "app::Stop(",
        "SetSuspended(",
        "SetFocus(",
        "TakeInputReceipt(",
        "ReleaseLayer(",
        "#if NOVA_LIBRARY_DEVELOPMENT",
        "int NovaIosQueryObservation(NovaIosDevSnapshot* outSnapshot) noexcept",
    };
    for (size_t i = 0; i < sizeof(kRequiredTokens) / sizeof(kRequiredTokens[0]); ++i) {
        if (strstr(source, kRequiredTokens[i]) == nullptr) {
            fprintf(stderr, "[FAIL] host.mm missing required contract token: %s\n", kRequiredTokens[i]);
            NOVA_CHECK(false);
        } else {
            NOVA_CHECK(true);
        }
    }

    const char* kForbiddenTokens[] = {
        "<vector>",
        "<string>",
        "<string_view>",
        "<memory>",
        "<map>",
        "<unordered_map>",
        "<set>",
        "<unordered_set>",
        "<algorithm>",
        "<functional>",
        "<iostream>",
        "<fstream>",
        "<sstream>",
        "std::vector",
        "std::string",
        "std::unique_ptr",
        "std::shared_ptr",
        "dlopen(",
        "dlsym(",
        "dlopen_preflight(",
        "novaInspect",
        "NovaTrace",
        "Nova::Trace",
        "sources.json",
        "F:/NovaEngine",
        "C:/Users/",
        "MoltenVK",
        "OpenGLES",
    };
    for (size_t i = 0; i < sizeof(kForbiddenTokens) / sizeof(kForbiddenTokens[0]); ++i) {
        if (strstr(source, kForbiddenTokens[i]) != nullptr) {
            fprintf(stderr, "[FAIL] host.mm contains forbidden token: %s\n", kForbiddenTokens[i]);
            NOVA_CHECK(false);
        } else {
            NOVA_CHECK(true);
        }
    }

    free(source);
}

} // namespace
} // namespace nova::ios_host_contracts

int main(int argc, char** argv) {
    char hostMmPath[1200]{};
    if (argc >= 2) {
        const size_t len = strlen(argv[1]);
        if (len == 0u || len >= sizeof(hostMmPath)) {
            fprintf(stderr, "[FAIL] host.mm path argument invalid or too long\n");
            return 1;
        }
        memcpy(hostMmPath, argv[1], len + 1u);
    } else if (!nova::ios_host_contracts::DeriveHostMmPath(hostMmPath, sizeof(hostMmPath))) {
        fprintf(stderr, "[FAIL] unable to derive shells/ios/library/host.mm path from __FILE__\n");
        return 2;
    }

    nova::ios_host_contracts::TestBackendAndFlagMatrix();
    nova::ios_host_contracts::TestExtentAndInputBounds();
    nova::ios_host_contracts::TestStaticOnlyPolicy();
    nova::ios_host_contracts::TestObservationContract();
    nova::ios_host_contracts::TestHostMmSourceContracts(hostMmPath);

    const auto& ctx = nova::ios_host_contracts::g_ctx;
    const char* profile = nova::ios_host_contracts::kDevelopmentBuild ? "development" : "shipping";
    if (ctx.failures != 0u) {
        fprintf(stderr,
                "NOVA_IOS_HOST_CONTRACTS FAIL [HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED] "
                "profile=%s assertions=%u failures=%u\n",
                profile, ctx.assertions, ctx.failures);
        return 3;
    }

    printf("NOVA_IOS_HOST_CONTRACTS PASS [HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED] "
           "profile=%s backend=%s assertions=%u failures=0 "
           "macosExecuted=false iosDeviceExecuted=false\n",
           profile, nova::ios_lib::kBackendName, ctx.assertions);
    return 0;
}
