// HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED until compiled and executed on
// macOS with Xcode 27+ (iOS 15.0+ / iPadOS 15.0+ arm64, Metal Apple3, MSL 2.4
// per ADR-0031).
//
// Strictly zero-STL (ADR-0012). Mirrors shells/android/library/host.cpp and
// shells/web/library/host.cpp over templates/library/shared/application.hpp.
// Single-owner main-thread Objective-C++ host over CAMetalLayer with:
//   - Strict touch/cancel, background/resume, interruption, resize, and loss recovery
//   - App Store static-only plugin compliance (no dlopen; rejects dynamic libraries)
//   - Shipping isolation (zero dev observation hooks when NOVA_LIBRARY_DEVELOPMENT=0)

#include "host.hpp"

#include "application.hpp"
#include "packages.hpp"

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <TargetConditionals.h>
#include <mach-o/dyld.h>
#include <os/log.h>

#if !defined(__APPLE__) || !defined(TARGET_OS_IPHONE) || !TARGET_OS_IPHONE
#error "shells/ios/library/host.mm requires Apple iOS/iPadOS SDK (Xcode 27+, iOS 15.0+ arm64)"
#endif

#if TARGET_OS_SIMULATOR
#error "The iOS Metal host requires physical iPhoneOS arm64"
#endif

#if defined(__IPHONE_OS_VERSION_MIN_REQUIRED) && __IPHONE_OS_VERSION_MIN_REQUIRED < 150000
#error "ADR-0031 requires iOS/iPadOS 15.0 minimum deployment target"
#endif

#if !defined(__aarch64__)
#error "ADR-0031 requires arm64 (Apple Silicon / iPhoneOS arm64)"
#endif

#ifndef NOVA_LIBRARY_MANAGED
#define NOVA_LIBRARY_MANAGED 0
#endif

#ifndef NOVA_LIBRARY_DEVELOPMENT
#define NOVA_LIBRARY_DEVELOPMENT 0
#endif

#ifndef NOVA_LIBRARY_BUILD_ID
#define NOVA_LIBRARY_BUILD_ID ""
#endif

namespace {

using namespace nova;
namespace g = nova::graphics;
namespace r = nova::resources;
namespace ios = nova::ios_lib;

constexpr size_t kPathCapacity = 1024;
constexpr size_t kLogCapacity = 2048;

struct IosHost {
    app::Application application{};
    void* layer = nullptr; // Retained CAMetalLayer* reference (owned until Stop completes).
    uint64_t frame = 0;
    uint64_t generation = 1;
    bool started = false;
    bool stopping = false;
    Status stopError = Status::Ok;
    bool active = false;
    bool lost = false;
    bool interrupted = false;
    bool read = true;
    bool loggedMetal = false;
    bool captureQueued = false;
    uint8_t* pixels = nullptr;
    size_t capacity = 0;
    char dirP[kPathCapacity]{};
    char dirQ[kPathCapacity]{};
#if NOVA_LIBRARY_DEVELOPMENT
    bool observationLive = false;
    uint64_t device = 0;
    uint32_t outfit = 0;
    uint32_t desired = 0;
#endif
};

IosHost g_host{};

uint64_t MonotonicNs() noexcept {
    struct timespec ts {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

int Result(Status status) noexcept {
    return static_cast<int>(status);
}

const char* Boolean(bool value) noexcept {
    return value ? "true" : "false";
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void LogLine(const char* format, ...) noexcept {
    char buffer[kLogCapacity]{};
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (written <= 0) {
        return;
    }
    printf("%s\n", buffer);
    fflush(stdout);
    os_log(OS_LOG_DEFAULT, "%{public}s", buffer);
}

void DigestHex(const r::Digest& digest, char (&hex)[65]) noexcept {
    constexpr char kDigits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest.bytes); ++i) {
        hex[i * 2] = kDigits[digest.bytes[i] >> 4];
        hex[i * 2 + 1] = kDigits[digest.bytes[i] & 15];
    }
    hex[64] = '\0';
}

CAMetalLayer* ValidateMetalLayer(void* rawLayer) noexcept {
    if (!rawLayer) {
        return nil;
    }
#if __has_feature(objc_arc)
    id candidate = (__bridge id)rawLayer;
#else
    id candidate = static_cast<id>(rawLayer);
#endif
    if (![candidate isKindOfClass:[CAMetalLayer class]]) {
        return nil;
    }
    return static_cast<CAMetalLayer*>(candidate);
}

void* RetainLayer(CAMetalLayer* layer) noexcept {
    if (!layer) {
        return nullptr;
    }
#if __has_feature(objc_arc)
    return (__bridge_retained void*)layer;
#else
    return static_cast<void*>([layer retain]);
#endif
}

void ReleaseLayer(void*& ref) noexcept {
    if (!ref) {
        return;
    }
#if __has_feature(objc_arc)
    CAMetalLayer* owned = (__bridge_transfer CAMetalLayer*)ref;
    (void)owned;
#else
    [static_cast<CAMetalLayer*>(ref) release];
#endif
    ref = nullptr;
}

void ConfigureLayer(CAMetalLayer* layer, int width, int height) noexcept {
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.drawableSize = CGSizeMake(static_cast<CGFloat>(width), static_cast<CGFloat>(height));
}

Status Reserve(uint32_t width, uint32_t height) noexcept {
    if (!width || !height || static_cast<uint64_t>(width) > static_cast<uint64_t>(SIZE_MAX / 4u) / height) {
        return Status::Invalid;
    }
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (bytes <= g_host.capacity) {
        return Status::Ok;
    }
    void* replacement = realloc(g_host.pixels, bytes);
    if (!replacement) {
        return Status::Capacity;
    }
    g_host.pixels = static_cast<uint8_t*>(replacement);
    g_host.capacity = bytes;
    return Status::Ok;
}

Status JoinDir(const char* root, const char* child, char* out, size_t cap) noexcept {
    if (!ios::IsSafeContentRoot(root) || !child || !child[0] || !ios::IsSafeContentRoot(child)) {
        return Status::Invalid;
    }
    const int n = snprintf(out, cap, "%s/%s", root, child);
    if (n <= 0 || static_cast<size_t>(n) >= cap) {
        return Status::Capacity;
    }
    return Status::Ok;
}

// App Store static-only enforcement: reject embedded dynamic libraries/frameworks
// and, for native no-VM builds, verify that no managed VM library is loaded.
Status VerifyStaticOnlyCompliance() noexcept {
    NSBundle* mainBundle = [NSBundle mainBundle];
    const char* bundlePath = mainBundle.bundlePath ? mainBundle.bundlePath.fileSystemRepresentation : nullptr;
    const char* execPath = mainBundle.executablePath ? mainBundle.executablePath.fileSystemRepresentation : nullptr;
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char* imageName = _dyld_get_image_name(i);
        if (!imageName) {
            continue;
        }
        if (ios::IsForbiddenAppBundleImage(imageName, bundlePath, execPath)) {
            LogLine("NOVA_IOS {\"event\":\"staticPolicyViolation\",\"backend\":\"%s\",\"reason\":\"dynamicImage\"}",
                    ios::kBackendName);
            return Status::Unsupported;
        }
#if !NOVA_LIBRARY_MANAGED
        if (ios::IsManagedVmImage(imageName)) {
            LogLine("NOVA_IOS {\"event\":\"staticPolicyViolation\",\"backend\":\"%s\",\"reason\":\"vmInNativeBuild\"}",
                    ios::kBackendName);
            return Status::Incompatible;
        }
#endif
    }
    return Status::Ok;
}

#if NOVA_LIBRARY_DEVELOPMENT
void UpdateObservation(uint64_t device) noexcept {
    g_host.device = device;
}

void EndObservation() noexcept {
    g_host.observationLive = false;
    g_host.device = 0;
    g_host.outfit = 0;
    g_host.desired = 0;
}
#endif

Status Receipts() noexcept {
    const RuntimeToken runtime = g_host.application.runtime;
    for (uint32_t i = 0; i < kInputCapacity; ++i) {
        InputReceipt receipt{};
        const Status status = TakeInputReceipt(runtime, receipt);
        if (status != Status::Ok) {
            return status == Status::Pending ? Status::Ok : status;
        }
        LogLine("NOVA_IOS {\"event\":\"receipt\",\"frame\":%" PRIu64 ",\"serial\":%" PRIu64
                ",\"result\":%u,\"deliveredFrame\":%" PRIu64 "}",
                g_host.frame, receipt.serial, static_cast<unsigned>(receipt.result), receipt.frame.frameId);
    }
    return Status::Ok;
}

Status Suspend() noexcept {
    g_host.active = false;
    g_host.read = true;
    g_host.captureQueued = false;
    // Suspending revokes focus, cancels undelivered edges, bumps input generation,
    // and resets elapsed time baseline on the first resumed frame.
    const Status status = SetSuspended(g_host.application.runtime, true);
    return status == Status::Ok ? Receipts() : status;
}

Status StopInput() noexcept {
    RuntimeInfo info{};
    const Status queried = QueryRuntime(g_host.application.runtime, info);
    if (queried != Status::Ok) {
        return queried;
    }
    if (info.state == RuntimeState::Stopping && info.stopRequested) {
        g_host.active = false;
        return Receipts();
    }
    return Suspend();
}

Status LogState(int flags) noexcept {
    const app::Application& application = g_host.application;
    InputState input{};
    const Status queried = QueryInput(application.runtime, input);
    if (queried != Status::Ok) {
        return queried;
    }
    g::Stats gpu{};
    const Status inspected = g::Inspect(*application.display, gpu);
    if (inspected != Status::Ok) {
        return inspected;
    }
#if NOVA_LIBRARY_DEVELOPMENT
    UpdateObservation(gpu.device);
#endif
    LogLine("NOVA_IOS {\"event\":\"state\",\"backend\":\"%s\",\"frame\":%" PRIu64
            ",\"flags\":%d,\"active\":%s,\"suspended\":%s,\"focused\":%s,\"lost\":%s,\"interrupted\":%s"
            ",\"generation\":%" PRIu64 ",\"pressed\":%" PRIu64 ",\"captured\":%" PRIu64
            ",\"width\":%" PRIu32 ",\"height\":%" PRIu32 ",\"device\":%" PRIu64
            ",\"targetGeneration\":%" PRIu64 ",\"gpuState\":%u,\"vendor\":\"0x%" PRIx32 "\",\"adapter\":\"0x%" PRIx32 "\"}",
            ios::kBackendName, g_host.frame, flags, Boolean(g_host.active), Boolean(input.suspended),
            Boolean(input.focused), Boolean(g_host.lost), Boolean(g_host.interrupted), input.generation,
            input.pressed, input.captured, application.surface.width, application.surface.height, gpu.device,
            application.surface.generation, static_cast<unsigned>(gpu.state), gpu.adapterVendor, gpu.adapterDevice);
    return Status::Ok;
}

// Report the same families as the RHI admission check. Only a validated
// first readback confirms that the offline MSL 2.4 quad pipeline worked.
unsigned AppleFamily(id<MTLDevice> device) noexcept {
    if (@available(iOS 17.0, *)) {
        if ([device supportsFamily:MTLGPUFamilyApple9]) return 9;
    }
    if ([device supportsFamily:MTLGPUFamilyApple8]) return 8;
    if ([device supportsFamily:MTLGPUFamilyApple7]) return 7;
    if ([device supportsFamily:MTLGPUFamilyApple6]) return 6;
    if ([device supportsFamily:MTLGPUFamilyApple5]) return 5;
    if ([device supportsFamily:MTLGPUFamilyApple4]) return 4;
    if ([device supportsFamily:MTLGPUFamilyApple3]) return 3;
    return 0;
}

Status LogMetal() noexcept {
    CAMetalLayer* layer = ValidateMetalLayer(g_host.layer);
    id<MTLDevice> device = layer.device;
    const unsigned family = AppleFamily(device);
    const char* name = device.name.UTF8String;
    if (!family || !name || !*name) {
        return Status::Unsupported;
    }
    char escaped[512]{};
    size_t used = 0;
    for (; *name; ++name) {
        if (static_cast<unsigned char>(*name) < 0x20 || used + 2 >= sizeof(escaped)) {
            return Status::Invalid;
        }
        if (*name == '"' || *name == '\\') {
            escaped[used++] = '\\';
        }
        escaped[used++] = *name;
    }
    const NSOperatingSystemVersion OS = [NSProcessInfo processInfo].operatingSystemVersion;
    LogLine("NOVA_METAL {\"ready\":%s,\"backend\":\"metal\",\"simulator\":%s,\"gpuFamily\":\"Apple%u\","
            "\"mslVersion\":\"2.4\",\"osVersion\":\"%ld.%ld.%ld\",\"deviceName\":\"%s\",\"readbackSupported\":%s}",
            Boolean(true), Boolean(false), family, static_cast<long>(OS.majorVersion),
            static_cast<long>(OS.minorVersion), static_cast<long>(OS.patchVersion), escaped, Boolean(true));
    return Status::Ok;
}

Status Present(const app::Frame& frame) noexcept {
    InputState input{};
    const Status queried = QueryInput(g_host.application.runtime, input);
    if (queried != Status::Ok) {
        return queried;
    }
    const g::Receipt& receipt = frame.receipt;
    if (receipt.readback != Status::Ok || receipt.width != g_host.application.surface.width ||
        receipt.height != g_host.application.surface.height || receipt.frame != frame.report.token ||
        receipt.token.device != frame.gpu.device ||
        receipt.targetGeneration != g_host.application.surface.generation) {
        return Status::Stale;
    }
    const size_t offset = (static_cast<size_t>(receipt.height / 2u) * receipt.width + receipt.width / 2u) * 4u;
    if (!g_host.pixels || offset + 4u > g_host.capacity) {
        return Status::Capacity;
    }
    if (!g_host.loggedMetal) {
        const Status capability = LogMetal();
        if (capability != Status::Ok) {
            return capability;
        }
        g_host.loggedMetal = true;
    }
    const uint8_t* pixel = g_host.pixels + offset;
    char build[65]{};
    char revision[65]{};
    DigestHex(receipt.mount.buildId, build);
    DigestHex(receipt.mount.version.revision, revision);
    const project::Game& game = frame.game;
    LogLine("NOVA_IOS {\"event\":\"present\",\"backend\":\"%s\",\"frame\":%" PRIu64
            ",\"width\":%" PRIu32 ",\"height\":%" PRIu32 ",\"elapsedNs\":%" PRIu64 ",\"mount\":%" PRIu64
            ",\"build\":\"%s\",\"revision\":\"%s\",\"device\":%" PRIu64 ",\"targetGeneration\":%" PRIu64
            ",\"submission\":%" PRIu64 ",\"present\":%" PRIu64 ",\"outfit\":%" PRIu32 ",\"desired\":%" PRIu32
            ",\"r\":%u,\"g\":%u,\"b\":%u,\"a\":%u,\"managed\":%s,\"sdkCalls\":%" PRIu64 ",\"batched\":%" PRIu64
            ",\"copiedBytes\":%" PRIu64 ",\"managedBytes\":%" PRIu64 ",\"gc0\":%" PRIu32 ",\"gc1\":%" PRIu32
            ",\"gc2\":%" PRIu32 ",\"callbacks\":%" PRIu64 ",\"settled\":%" PRIu64 ",\"generation\":%" PRIu64
            ",\"pressed\":%" PRIu64 ",\"captured\":%" PRIu64 "}",
            ios::kBackendName, g_host.frame, receipt.width, receipt.height, frame.elapsedNs,
            receipt.mount.version.mount, build, revision, frame.gpu.device, receipt.targetGeneration,
            receipt.submission, frame.gpu.presented, frame.outfit, frame.desired, static_cast<unsigned>(pixel[0]),
            static_cast<unsigned>(pixel[1]), static_cast<unsigned>(pixel[2]), static_cast<unsigned>(pixel[3]),
            Boolean(game.managed), game.sdkCalls, game.batched, game.copiedBytes, game.managedBytes, game.gc[0],
            game.gc[1], game.gc[2], game.callbacks, game.settled, input.generation, input.pressed, input.captured);
    return Status::Ok;
}

Status HandleInterrupted(Status tick, const app::Frame& frame) noexcept {
    // Only confirmed GPU/surface loss authorizes suspension and recovery.
    // Quarantine or a failed game callback must never be masked as surface loss.
    // Never replay a game frame that already ran.
    if (tick != Status::Unavailable && tick != Status::Stale && tick != Status::Failed) {
        return tick;
    }
    app::Application& application = g_host.application;
    RuntimeInfo info{};
    g::Stats gpu{};
    if (QueryRuntime(application.runtime, info) != Status::Ok || info.state != RuntimeState::Ready ||
        info.stopRequested || g::Inspect(*application.display, gpu) != Status::Ok || gpu.state != g::State::Lost) {
        return tick;
    }
    const FrameReport& report = frame.report;
    if (report.closed) {
        if (!report.entered || report.token.runtime != application.runtime ||
            report.token.frameId != g_host.frame + 1) {
            return tick;
        }
        g_host.frame = report.token.frameId;
    } else if (report.entered || report.token != FrameToken{} || tick != Status::Unavailable) {
        return tick;
    }
    const Status suspended = Suspend();
    if (suspended != Status::Ok) {
        return suspended;
    }
    g_host.lost = true;
    LogLine("NOVA_IOS {\"event\":\"interrupted\",\"backend\":\"%s\",\"frame\":%" PRIu64 ",\"device\":%" PRIu64
            ",\"consumed\":%s,\"submitted\":%s,\"status\":%d}",
            ios::kBackendName, g_host.frame, gpu.device, Boolean(report.closed), Boolean(report.submitted),
            Result(tick));
    return report.closed ? Status::Cancelled : Status::Pending;
}

} // namespace

extern "C" {

const char* NovaIosBackendName(void) noexcept {
    return ios::kBackendName;
}

int NovaIosStart(void* entry, void* metalLayer, const char* contentRoot, int width, int height) noexcept {
    @autoreleasepool {
        if (g_host.started || g_host.stopping || !metalLayer || !ios::IsValidExtent(width, height)) {
            return Result(Status::Invalid);
        }
        if (ios::IsForbiddenDynamicLibraryPath(contentRoot)) {
            return Result(Status::Unsupported);
        }
        CAMetalLayer* layer = ValidateMetalLayer(metalLayer);
        if (!layer) {
            return Result(Status::Invalid);
        }
        const Status compliant = VerifyStaticOnlyCompliance();
        if (compliant != Status::Ok) {
            return Result(compliant);
        }

        char dirP[kPathCapacity]{};
        char dirQ[kPathCapacity]{};
        const Status joinP = JoinDir(contentRoot, app::kPackages[0].directory, dirP, sizeof(dirP));
        if (joinP != Status::Ok) {
            return Result(joinP);
        }
        const Status joinQ = JoinDir(contentRoot, app::kPackages[1].directory, dirQ, sizeof(dirQ));
        if (joinQ != Status::Ok) {
            return Result(joinQ);
        }

        app::Config config{};
        config.target = r::Target::Ios;
        config.profile = NOVA_LIBRARY_DEVELOPMENT ? r::Profile::Development : r::Profile::Shipping;
        config.abi = app::kAbi;

#if NOVA_LIBRARY_MANAGED
        if (!entry || reinterpret_cast<NovaLangEntryFn>(entry)(&NovaLangBind, &config.game) != NOVA_LANG_OK) {
            return Result(Status::Incompatible);
        }
#else
        if (entry || !project::BindNative(config.game)) {
            return Result(Status::Incompatible);
        }
#endif

        const Status reserved = Reserve(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        if (reserved != Status::Ok) {
            return Result(reserved);
        }

        memcpy(g_host.dirP, dirP, sizeof(g_host.dirP));
        memcpy(g_host.dirQ, dirQ, sizeof(g_host.dirQ));
        ConfigureLayer(layer, width, height);
        void* retained = RetainLayer(layer);
        if (!retained) {
            free(g_host.pixels);
            g_host.pixels = nullptr;
            g_host.capacity = 0;
            return Result(Status::Failed);
        }

        config.surface = {retained, nullptr, static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, 1};
        config.packages[0] = {g_host.dirP, app::kPackages[0].compatibility, app::kPackages[0].delivery};
        config.packages[1] = {g_host.dirQ, app::kPackages[1].compatibility, app::kPackages[1].delivery};

        g_host.layer = retained;
        g_host.frame = 0;
        g_host.generation = 1;
        g_host.stopping = false;
        g_host.stopError = Status::Ok;
        g_host.active = false;
        g_host.lost = false;
        g_host.interrupted = false;
        g_host.read = true;
        g_host.loggedMetal = false;
        g_host.captureQueued = false;
        g_host.started = true;

        const Status opened = app::Open(g_host.application, config);
        LogLine("NOVA_IOS {\"event\":\"application\",\"backend\":\"%s\",\"appBuildId\":\"%s\",\"runtime\":%" PRIu32
                ",\"generation\":%" PRIu32 ",\"abi\":%" PRIu32 ",\"managed\":%s,\"development\":%s,\"status\":%d}",
                ios::kBackendName, NOVA_LIBRARY_BUILD_ID, g_host.application.runtime.id,
                g_host.application.runtime.generation, config.abi, Boolean(NOVA_LIBRARY_MANAGED != 0),
                Boolean(NOVA_LIBRARY_DEVELOPMENT != 0), Result(opened));
        if (opened != Status::Ok) {
            const Status cleanup = app::Stop(g_host.application);
            if (cleanup == Status::Pending) {
                // Keep layer and host state rooted until caller finishes draining NovaIosStop.
                g_host.stopping = true;
                g_host.stopError = opened;
            } else {
                free(g_host.pixels);
                g_host.pixels = nullptr;
                g_host.capacity = 0;
                ReleaseLayer(g_host.layer);
                g_host.started = false;
            }
            return Result(opened);
        }
#if NOVA_LIBRARY_DEVELOPMENT
        g_host.observationLive = true;
        g_host.outfit = 0;
        g_host.desired = 0;
        g::Stats gpu{};
        if (g_host.application.display && g::Inspect(*g_host.application.display, gpu) == Status::Ok) {
            UpdateObservation(gpu.device);
        }
#endif
        return Result(Status::Ok);
    }
}

int NovaIosState(int flags, void* metalLayer, int width, int height) noexcept {
    @autoreleasepool {
        if (!g_host.started || g_host.stopping || !g_host.application.display || !ios::IsValidFlags(flags)) {
            return Result(Status::Invalid);
        }
        CAMetalLayer* nextLayer = metalLayer ? ValidateMetalLayer(metalLayer) : nil;
        if (metalLayer && !nextLayer) {
            return Result(Status::Invalid);
        }
        const bool hasValidExtent = ios::IsValidExtent(width, height);
        if ((flags & ios::kSized) && (!nextLayer || !hasValidExtent)) {
            return Result(Status::Invalid);
        }

        app::Application& application = g_host.application;
        const bool isInterrupted = (flags & ios::kInterrupted) != 0;
        const bool active = ios::IsActiveFlags(flags);
        const bool hasLayer = (nextLayer != nil) && hasValidExtent;
        const bool layerChanged = hasLayer && (metalLayer != g_host.layer);
        const bool resized = hasLayer && (application.surface.width != static_cast<uint32_t>(width) ||
                                          application.surface.height != static_cast<uint32_t>(height));

        if (ios::RequiresSuspend(flags, layerChanged, resized, g_host.lost)) {
            const Status status = Suspend();
            if (status != Status::Ok) {
                return Result(status);
            }
        }
        g_host.interrupted = isInterrupted;

        if (flags & ios::kLost) {
            g_host.lost = true;
        } else if (hasLayer && (layerChanged || resized || g_host.lost)) {
            if (g_host.generation == UINT64_MAX) {
                return Result(Status::Capacity);
            }
            const Status mem = Reserve(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
            if (mem != Status::Ok) {
                return Result(mem);
            }
            ConfigureLayer(nextLayer, width, height);
            void* retainedNext = layerChanged ? RetainLayer(nextLayer) : g_host.layer;
            if (!retainedNext) {
                return Result(Status::Failed);
            }

            g::Surface target = application.surface;
            target.window = retainedNext;
            target.width = static_cast<uint32_t>(width);
            target.height = static_cast<uint32_t>(height);
            target.generation = g_host.generation + 1;

            // Replacing CAMetalLayer or recovering from loss requires a fresh Metal device.
            const Status changed =
                (g_host.lost || layerChanged) ? app::Recover(application, target) : app::Resize(application, target);
            if (changed != Status::Ok) {
                if (layerChanged) {
                    ReleaseLayer(retainedNext);
                }
                return Result(changed);
            }
            g_host.generation = target.generation;
            if (layerChanged) {
                ReleaseLayer(g_host.layer);
                g_host.layer = retainedNext;
            }
            g_host.lost = false;
        }

        if (active && !g_host.active && !g_host.lost && !g_host.interrupted) {
            const Status resumed = SetSuspended(application.runtime, false);
            if (resumed != Status::Ok) {
                return Result(resumed);
            }
            const Status focused = SetFocus(application.runtime, true);
            if (focused != Status::Ok) {
                return Result(focused);
            }
            g_host.active = true;
        }
        return Result(LogState(flags));
    }
}

int NovaIosInput(int kind, int code, int x, int y) noexcept {
    if (!g_host.active || g_host.stopping || g_host.lost || g_host.interrupted) {
        return Result(Status::Unavailable);
    }
    const g::Surface& surface = g_host.application.surface;
    if (!ios::IsValidInput(kind, code, x, y, surface.width, surface.height)) {
        return Result(Status::Invalid);
    }
    const InputKind type = static_cast<InputKind>(kind);
    // A loss before entering a frame also returns Pending, like an upload
    // warm-up. Never forward an old UIKit touch-end into the new generation.
    if (kind == NOVA_IOS_INPUT_UNCAPTURE && !g_host.captureQueued) {
        return Result(Status::Stale);
    }
    if (kind == NOVA_IOS_INPUT_CAPTURE && g_host.captureQueued) {
        return Result(Status::Conflict);
    }
    const RuntimeToken runtime = g_host.application.runtime;
    InputState input{};
    const Status queried = QueryInput(runtime, input);
    if (queried != Status::Ok) {
        return Result(queried);
    }
    uint64_t serial = 0;
    InputEdge edge{input.generation, type, static_cast<uint32_t>(code), false};
    const bool touch = kind == NOVA_IOS_INPUT_CAPTURE || kind == NOVA_IOS_INPUT_UNCAPTURE;
    if (touch) {
        edge.x = x;
        edge.y = y;
        edge.hasPosition = true;
    }
    const Status queued = QueueInput(runtime, edge, serial);
    if (queued == Status::Ok) {
        if (touch) {
            g_host.captureQueued = kind == NOVA_IOS_INPUT_CAPTURE;
        }
        g_host.read = true;
        LogLine("NOVA_IOS {\"event\":\"input\",\"frame\":%" PRIu64 ",\"serial\":%" PRIu64
                ",\"kind\":%d,\"code\":%d,\"x\":%d,\"y\":%d,\"generation\":%" PRIu64 "}",
                g_host.frame, serial, kind, code, x, y, input.generation);
    }
    return Result(queued);
}

int NovaIosTick(void) noexcept {
    @autoreleasepool {
        if (!g_host.started || g_host.stopping) {
            return Result(Status::Invalid);
        }
        app::Application& application = g_host.application;
        if (!g_host.active || g_host.lost || g_host.interrupted) {
            const Status pumped = Pump(application.runtime);
            return Result(pumped == Status::Ok ? Status::Pending : pumped);
        }
        const bool read = g_host.read;
        const g::Pixels pixels = read ? g::Pixels{g_host.pixels, g_host.capacity} : g::Pixels{};
        app::Frame frame{};
        const Status tick = app::Tick(application, MonotonicNs(), pixels, frame);
        if (tick != Status::Ok) {
            return Result(HandleInterrupted(tick, frame));
        }
        if (!frame.report.entered || !frame.report.closed || !frame.report.submitted ||
            frame.report.token.frameId != g_host.frame + 1 || frame.receipt.present != Status::Ok) {
            return Result(Status::Failed);
        }
        g_host.frame = frame.report.token.frameId;
#if NOVA_LIBRARY_DEVELOPMENT
        g_host.outfit = frame.outfit;
        g_host.desired = frame.desired;
        UpdateObservation(frame.gpu.device);
#endif
        const Status receipts = Receipts();
        if (receipts != Status::Ok) {
            return Result(receipts);
        }
        g_host.read = frame.outfit != frame.desired && frame.change.phase != r::Phase::Rejected &&
                      frame.change.phase != r::Phase::Cancelled;
        return Result(read ? Present(frame) : Status::Ok);
    }
}

int NovaIosStop(void) noexcept {
    @autoreleasepool {
        if (!g_host.started) {
            return Result(Status::Ok);
        }
        if (!g_host.stopping) {
            g_host.stopping = true;
#if NOVA_LIBRARY_DEVELOPMENT
            EndObservation();
#endif
            if (g_host.active) {
                const Status suspended = StopInput();
                if (suspended != Status::Ok) {
                    g_host.stopError = suspended;
                }
            }
        }
        const Status cleanup = app::Stop(g_host.application);
        const Status stopped = cleanup == Status::Ok ? g_host.stopError : cleanup;
        if (stopped != Status::Pending) {
            free(g_host.pixels);
            g_host.pixels = nullptr;
            g_host.capacity = 0;
            ReleaseLayer(g_host.layer);
            g_host.started = false;
            g_host.stopping = false;
            g_host.active = false;
            g_host.lost = false;
            g_host.interrupted = false;
            g_host.stopError = Status::Ok;
            const project::Game& game = g_host.application.finalGame;
            LogLine("NOVA_IOS {\"event\":\"release\",\"backend\":\"%s\",\"frame\":%" PRIu64
                    ",\"status\":%d,\"runtime\":%" PRIu32 ",\"display\":%s,\"state\":%s,\"gameFrames\":%" PRIu64
                    ",\"callbacks\":%" PRIu64 ",\"settled\":%" PRIu64 ",\"cancelled\":%" PRIu64
                    ",\"sourceReferences\":%" PRIu64 "}",
                    ios::kBackendName, g_host.frame, Result(stopped), g_host.application.runtime.id,
                    Boolean(g_host.application.display != nullptr), Boolean(g_host.application.state != nullptr),
                    game.frames, game.callbacks, game.settled, game.cancelled, g_host.application.sourceReferences);
        }
        return Result(stopped);
    }
}

#if NOVA_LIBRARY_DEVELOPMENT
int NovaIosQueryObservation(NovaIosDevSnapshot* outSnapshot) noexcept {
    if (!outSnapshot) {
        return Result(Status::Invalid);
    }
    if (!g_host.started || g_host.stopping || !g_host.observationLive) {
        return Result(Status::Unavailable);
    }
    const app::Application& app = g_host.application;
    outSnapshot->runtime = app.runtime.id;
    outSnapshot->generation = app.runtime.generation;
    outSnapshot->frame = g_host.frame;
    outSnapshot->device = g_host.device;
    outSnapshot->targetGeneration = app.surface.generation;
    outSnapshot->width = app.surface.width;
    outSnapshot->height = app.surface.height;
    outSnapshot->outfit = g_host.outfit;
    outSnapshot->desired = g_host.desired;
    outSnapshot->active = g_host.active ? 1u : 0u;
    outSnapshot->lost = g_host.lost ? 1u : 0u;
    outSnapshot->interrupted = g_host.interrupted ? 1u : 0u;
    return Result(Status::Ok);
}
#endif

} // extern "C"
