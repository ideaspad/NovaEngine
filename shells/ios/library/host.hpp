#pragma once
#ifndef NOVA_SHELLS_IOS_LIBRARY_HOST_HPP
#define NOVA_SHELLS_IOS_LIBRARY_HOST_HPP

// HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED until compiled and executed on
// macOS with Xcode 27+ (iOS 15.0+ / iPadOS 15.0+ arm64, Metal Apple3, MSL 2.4
// per ADR-0031).
//
// Strictly zero-STL (ADR-0012). Pure C/C++ public host ABI header: includes no
// Apple framework headers and no STL containers or streams. All entry points
// are single-owner main-thread calls returning int(nova::Status).
//
// Shipping isolation: when NOVA_LIBRARY_DEVELOPMENT is 0 or undefined, no
// development observation hook or snapshot structure is declared or exported.
//
// App Store static-only compliance: dynamic plugin libraries (.dylib/.so/.dll/
// embedded dynamic frameworks) are rejected fail-closed.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define NOVA_IOS_NOEXCEPT noexcept
#else
#define NOVA_IOS_NOEXCEPT
#endif

// Lifecycle & surface state bitmask for NovaIosState.
#define NOVA_IOS_FLAG_FOCUS 1
#define NOVA_IOS_FLAG_VISIBLE 2
#define NOVA_IOS_FLAG_LOST 4
#define NOVA_IOS_FLAG_SIZED 8
#define NOVA_IOS_FLAG_CANCEL 16
#define NOVA_IOS_FLAG_INTERRUPTED 32
#define NOVA_IOS_FLAG_ACTIVE (NOVA_IOS_FLAG_FOCUS | NOVA_IOS_FLAG_VISIBLE | NOVA_IOS_FLAG_SIZED)
#define NOVA_IOS_FLAG_ALL \
    (NOVA_IOS_FLAG_ACTIVE | NOVA_IOS_FLAG_LOST | NOVA_IOS_FLAG_CANCEL | NOVA_IOS_FLAG_INTERRUPTED)

// Input kinds matching nova::InputKind (Press=0/Release=1 code=0, Capture=2/Uncapture=3 code=1).
#define NOVA_IOS_INPUT_PRESS 0
#define NOVA_IOS_INPUT_RELEASE 1
#define NOVA_IOS_INPUT_CAPTURE 2
#define NOVA_IOS_INPUT_UNCAPTURE 3

#ifdef __cplusplus
extern "C" {
#endif

// Returns the active graphics backend identifier ("metal"). Never returns GLES or MoltenVK.
const char* NovaIosBackendName(void) NOVA_IOS_NOEXCEPT;

// Starts the single-owner iOS LIB host over a CAMetalLayer* (passed as unowned void*;
// retained internally until NovaIosStop completes).
//   entry:       nullptr when NOVA_LIBRARY_MANAGED == 0; NovaLangEntryFn when NOVA_LIBRARY_MANAGED != 0.
//   metalLayer:  non-null CAMetalLayer* pointer (bridged from UIView.layer).
//   contentRoot: UTF-8 directory containing p/ and the optional q/ revision.
//   width/height: positive drawable pixel extent.
// Returns int(nova::Status).
int NovaIosStart(void* entry, void* metalLayer, const char* contentRoot, int width, int height) NOVA_IOS_NOEXCEPT;

// Synchronizes focus, visibility, surface loss, resize, touch cancellation, and
// system/audio interruption state. Replacing metalLayer or recovering from kLost
// triggers app::Recover; same-layer extent changes trigger app::Resize.
// Returns int(nova::Status).
int NovaIosState(int flags, void* metalLayer, int width, int height) NOVA_IOS_NOEXCEPT;

// Enqueues a validated input edge using the authoritative runtime input generation.
// Rejects input with Unavailable while suspended, lost, interrupted, or stopping.
// Capture coordinates (x, y) are drawable pixels bounded by the active surface extent.
// Returns int(nova::Status).
int NovaIosInput(int kind, int code, int x, int y) NOVA_IOS_NOEXCEPT;

// Advances one CADisplayLink frame opportunity on the main thread.
// When inactive, pumps runtime maintenance and returns Pending without submitting GPU work.
// On confirmed device/surface loss, suspends cleanly and returns Pending (if no frame ran)
// or Cancelled (if a closed frame was interrupted; never replays).
int NovaIosTick(void) NOVA_IOS_NOEXCEPT;

// Requests orderly shutdown and drains ownership. Returns Pending while shutdown
// is still draining; caller must keep pumping NovaIosStop until non-Pending.
int NovaIosStop(void) NOVA_IOS_NOEXCEPT;

#if defined(NOVA_LIBRARY_DEVELOPMENT) && NOVA_LIBRARY_DEVELOPMENT != 0
// Development-only read-only observation snapshot (absent in Shipping builds).
// Borrows no internal storage and is invalidated on NovaIosStop.
typedef struct NovaIosDevSnapshot {
    uint32_t runtime;
    uint32_t generation;
    uint64_t frame;
    uint64_t device;
    uint64_t targetGeneration;
    uint32_t width;
    uint32_t height;
    uint32_t outfit;
    uint32_t desired;
    uint32_t active;
    uint32_t lost;
    uint32_t interrupted;
} NovaIosDevSnapshot;

int NovaIosQueryObservation(NovaIosDevSnapshot* outSnapshot) NOVA_IOS_NOEXCEPT;
#endif

#ifdef __cplusplus
} // extern "C"

namespace nova::ios_lib {

inline constexpr int kFocus = NOVA_IOS_FLAG_FOCUS;
inline constexpr int kVisible = NOVA_IOS_FLAG_VISIBLE;
inline constexpr int kLost = NOVA_IOS_FLAG_LOST;
inline constexpr int kSized = NOVA_IOS_FLAG_SIZED;
inline constexpr int kCancel = NOVA_IOS_FLAG_CANCEL;
inline constexpr int kInterrupted = NOVA_IOS_FLAG_INTERRUPTED;
inline constexpr int kActive = NOVA_IOS_FLAG_ACTIVE;
inline constexpr int kAllFlags = NOVA_IOS_FLAG_ALL;
inline constexpr const char* kBackendName = "metal";

namespace detail {

[[nodiscard]] constexpr char ToLowerAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] constexpr size_t StringLength(const char* text) noexcept {
    if (!text) {
        return 0;
    }
    size_t len = 0;
    while (text[len] != '\0') {
        ++len;
    }
    return len;
}

[[nodiscard]] constexpr bool EqualsExact(const char* lhs, const char* rhs) noexcept {
    if (!lhs || !rhs) {
        return false;
    }
    size_t i = 0;
    while (lhs[i] != '\0' && rhs[i] != '\0') {
        if (lhs[i] != rhs[i]) {
            return false;
        }
        ++i;
    }
    return lhs[i] == rhs[i];
}

[[nodiscard]] constexpr bool StartsWithExact(const char* text, const char* prefix) noexcept {
    if (!text || !prefix) {
        return false;
    }
    for (size_t i = 0; prefix[i] != '\0'; ++i) {
        if (text[i] != prefix[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool StartsWithIgnoreCase(const char* text, const char* prefix) noexcept {
    if (!text || !prefix) {
        return false;
    }
    for (size_t i = 0; prefix[i] != '\0'; ++i) {
        if (text[i] == '\0' || ToLowerAscii(text[i]) != ToLowerAscii(prefix[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool EndsWithIgnoreCase(const char* text, const char* suffix) noexcept {
    if (!text || !suffix) {
        return false;
    }
    const size_t textLen = StringLength(text);
    const size_t suffixLen = StringLength(suffix);
    if (suffixLen == 0 || textLen < suffixLen) {
        return false;
    }
    const size_t offset = textLen - suffixLen;
    for (size_t i = 0; i < suffixLen; ++i) {
        if (ToLowerAscii(text[offset + i]) != ToLowerAscii(suffix[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool ContainsIgnoreCase(const char* text, const char* needle) noexcept {
    if (!text || !needle || needle[0] == '\0') {
        return false;
    }
    const size_t textLen = StringLength(text);
    const size_t needleLen = StringLength(needle);
    if (textLen < needleLen) {
        return false;
    }
    for (size_t i = 0; i <= textLen - needleLen; ++i) {
        bool match = true;
        for (size_t j = 0; j < needleLen; ++j) {
            if (ToLowerAscii(text[i + j]) != ToLowerAscii(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] constexpr bool HasParentTraversal(const char* path) noexcept {
    if (!path) {
        return false;
    }
    size_t i = 0;
    while (path[i] != '\0') {
        const bool atSegmentStart = (i == 0 || path[i - 1] == '/' || path[i - 1] == '\\');
        if (atSegmentStart && path[i] == '.' && path[i + 1] == '.' &&
            (path[i + 2] == '\0' || path[i + 2] == '/' || path[i + 2] == '\\')) {
            return true;
        }
        ++i;
    }
    return false;
}

[[nodiscard]] constexpr bool IsAppleSystemImage(const char* imagePath) noexcept {
    return StartsWithExact(imagePath, "/System/") || StartsWithExact(imagePath, "/usr/lib/") ||
           StartsWithExact(imagePath, "/Developer/") || StartsWithExact(imagePath, "/Library/Developer/") ||
           StartsWithExact(imagePath, "/private/preboot/Cryptexes/OS/");
}

} // namespace detail

[[nodiscard]] constexpr bool IsValidFlags(int flags) noexcept {
    return (flags & ~kAllFlags) == 0;
}

// Active only when Focus, Visible, and Sized are set, and neither Lost nor Interrupted is set.
// Cancel is an edge trigger that suspends-and-resumes when combined with kActive.
[[nodiscard]] constexpr bool IsActiveFlags(int flags) noexcept {
    return IsValidFlags(flags) && ((flags & ~kCancel) == kActive);
}

[[nodiscard]] constexpr bool RequiresSuspend(int flags, bool layerChanged, bool resized, bool wasLost) noexcept {
    return !IsActiveFlags(flags) || layerChanged || resized || wasLost || ((flags & kCancel) != 0) ||
           ((flags & kInterrupted) != 0);
}

[[nodiscard]] constexpr bool IsValidExtent(int width, int height) noexcept {
    return width > 0 && height > 0 &&
           static_cast<uint64_t>(width) <= static_cast<uint64_t>(SIZE_MAX / 4u) / static_cast<uint64_t>(height);
}

[[nodiscard]] constexpr bool IsValidInput(int kind, int code, int x, int y, uint32_t surfaceWidth,
                                          uint32_t surfaceHeight) noexcept {
    if (kind < NOVA_IOS_INPUT_PRESS || kind > NOVA_IOS_INPUT_UNCAPTURE || code != kind / 2) {
        return false;
    }
    if (kind == NOVA_IOS_INPUT_CAPTURE) {
        if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= surfaceWidth ||
            static_cast<uint32_t>(y) >= surfaceHeight) {
            return false;
        }
    }
    return true;
}

// App Store static-only rule: reject dynamic native library descriptors and schemes.
[[nodiscard]] constexpr bool IsForbiddenDynamicLibraryPath(const char* path) noexcept {
    if (!path || path[0] == '\0') {
        return false;
    }
    return detail::StartsWithIgnoreCase(path, "dlopen:") || detail::StartsWithIgnoreCase(path, "dynlib:") ||
           detail::EndsWithIgnoreCase(path, ".dylib") || detail::EndsWithIgnoreCase(path, ".so") ||
           detail::EndsWithIgnoreCase(path, ".dll") || detail::EndsWithIgnoreCase(path, ".framework") ||
           detail::EndsWithIgnoreCase(path, ".bundle") || detail::ContainsIgnoreCase(path, ".framework/") ||
           detail::ContainsIgnoreCase(path, "/plugins/");
}

[[nodiscard]] constexpr bool IsSafeContentRoot(const char* path) noexcept {
    if (!path || path[0] == '\0') {
        return false;
    }
    if (detail::HasParentTraversal(path) || IsForbiddenDynamicLibraryPath(path)) {
        return false;
    }
    return true;
}

// Rejects any non-main-executable Mach-O image inside the app bundle (embedded .dylib,
// dynamic .framework, or PlugIns) and any non-Apple-system dynamic library loaded at runtime.
[[nodiscard]] constexpr bool IsForbiddenAppBundleImage(const char* imagePath, const char* bundlePath,
                                                       const char* executablePath) noexcept {
    if (!imagePath || imagePath[0] == '\0') {
        return false;
    }
    if (executablePath && detail::EqualsExact(imagePath, executablePath)) {
        return false;
    }
    if (bundlePath && bundlePath[0] != '\0') {
        size_t bundleLen = detail::StringLength(bundlePath);
        while (bundleLen > 1 && bundlePath[bundleLen - 1] == '/') {
            --bundleLen;
        }
        bool underBundle = true;
        for (size_t i = 0; i < bundleLen; ++i) {
            if (imagePath[i] != bundlePath[i]) {
                underBundle = false;
                break;
            }
        }
        if (underBundle && imagePath[bundleLen] == '/') {
            return true;
        }
    }
    if (detail::IsAppleSystemImage(imagePath)) {
        return false;
    }
    return detail::EndsWithIgnoreCase(imagePath, ".dylib") || detail::EndsWithIgnoreCase(imagePath, ".so") ||
           detail::EndsWithIgnoreCase(imagePath, ".dll") || detail::ContainsIgnoreCase(imagePath, ".framework/");
}

// Detects managed VM libraries so native no-VM builds can verify VM absence.
[[nodiscard]] constexpr bool IsManagedVmImage(const char* imagePath) noexcept {
    if (!imagePath || imagePath[0] == '\0') {
        return false;
    }
    return detail::ContainsIgnoreCase(imagePath, "libcoreclr") || detail::ContainsIgnoreCase(imagePath, "libhostfxr") ||
           detail::ContainsIgnoreCase(imagePath, "libmonosgen") || detail::ContainsIgnoreCase(imagePath, "libmonovm");
}

// Compile-time host contract self-checks.
static_assert(kActive == 11);
static_assert(kAllFlags == 63);
static_assert(IsValidFlags(kActive));
static_assert(IsValidFlags(kActive | kCancel));
static_assert(IsValidFlags(kActive | kInterrupted));
static_assert(!IsValidFlags(64));
static_assert(!IsValidFlags(-1));
static_assert(IsActiveFlags(kActive));
static_assert(IsActiveFlags(kActive | kCancel));
static_assert(!IsActiveFlags(kActive | kLost));
static_assert(!IsActiveFlags(kActive | kInterrupted));
static_assert(!IsActiveFlags(kFocus | kVisible));
static_assert(RequiresSuspend(kActive | kCancel, false, false, false));
static_assert(RequiresSuspend(kActive | kInterrupted, false, false, false));
static_assert(RequiresSuspend(kActive, true, false, false));
static_assert(RequiresSuspend(kActive, false, true, false));
static_assert(!RequiresSuspend(kActive, false, false, false));
static_assert(IsValidExtent(1170, 2532));
static_assert(!IsValidExtent(0, 2532));
static_assert(!IsValidExtent(1170, -1));
static_assert(IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 100, 200, 1170, 2532));
static_assert(!IsValidInput(NOVA_IOS_INPUT_CAPTURE, 1, 1170, 200, 1170, 2532));
static_assert(!IsValidInput(NOVA_IOS_INPUT_CAPTURE, 0, 100, 200, 1170, 2532));
static_assert(IsValidInput(NOVA_IOS_INPUT_UNCAPTURE, 1, -1, -1, 1170, 2532));
static_assert(IsSafeContentRoot("/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app"));
static_assert(!IsSafeContentRoot(""));
static_assert(!IsSafeContentRoot("/var/mobile/../etc"));
static_assert(!IsSafeContentRoot("/var/mobile/libplugin.dylib"));
static_assert(!IsSafeContentRoot("dlopen:libevil.dylib"));
static_assert(!IsForbiddenAppBundleImage(
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame"));
static_assert(IsForbiddenAppBundleImage(
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/Frameworks/Bad.framework/Bad",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame"));
static_assert(IsForbiddenAppBundleImage(
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/libplugin.dylib",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame"));
static_assert(!IsForbiddenAppBundleImage(
    "/System/Library/Frameworks/Metal.framework/Metal",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame"));
static_assert(!IsForbiddenAppBundleImage(
    "/usr/lib/libSystem.B.dylib",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame"));
static_assert(IsForbiddenAppBundleImage(
    "/var/mobile/Containers/Data/Application/UUID/Documents/injected.dylib",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app",
    "/var/mobile/Containers/Bundle/Application/UUID/NovaGame.app/NovaGame"));
static_assert(IsManagedVmImage("/private/var/containers/libcoreclr.dylib"));
static_assert(!IsManagedVmImage("/System/Library/Frameworks/Metal.framework/Metal"));

} // namespace nova::ios_lib
#endif // __cplusplus

#endif // NOVA_SHELLS_IOS_LIBRARY_HOST_HPP
