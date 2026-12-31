#include "application.hpp"
#include "packages.hpp"

#include <android/log.h>
#include <android/native_window.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {
using namespace nova;
namespace g = nova::graphics;
namespace r = nova::resources;

constexpr const char* kLogTag = "NovaAndroid";
constexpr int kFocus = 1;
constexpr int kVisible = 2;
constexpr int kLost = 4;
constexpr int kSized = 8;
constexpr int kCancel = 16;
constexpr int kActive = kFocus | kVisible | kSized;

#if defined(NOVA_ANDROID_BACKEND_VULKAN)
constexpr const char* kBackendName = "vulkan";
#else
constexpr const char* kBackendName = "gles3";
#endif

struct AndroidHost {
    app::Application application{};
    ANativeWindow* window = nullptr;
    uint64_t frame = 0;
    uint64_t generation = 1;
    bool started = false;
    bool stopping = false;
    Status stopError = Status::Ok;
    bool active = false;
    bool lost = false;
    bool loggedTickFailure = false;
    bool read = true;
    uint8_t* pixels = nullptr;
    size_t capacity = 0;
    char dirP[512]{};
    char dirQ[512]{};
};

AndroidHost g_host{};

void ResetHostState() noexcept {
    g_host.started = false;
    g_host.stopping = false;
    g_host.stopError = Status::Ok;
    g_host.active = false;
    g_host.lost = false;
    g_host.frame = 0;
    g_host.generation = 1;
    g_host.loggedTickFailure = false;
    g_host.read = true;
    g_host.dirP[0] = '\0';
    g_host.dirQ[0] = '\0';
}

void ReleasePixelBuffer() noexcept {
    free(g_host.pixels);
    g_host.pixels = nullptr;
    g_host.capacity = 0;
}

Status BuildConfig(ANativeWindow* window, uint32_t width, uint32_t height, uint64_t generation, void* entry,
                   app::Config& out) noexcept {
    out = {};
    out.surface = {window, nullptr, width, height, 1, generation};
    out.target = r::Target::Android;
    out.profile = NOVA_LIBRARY_DEVELOPMENT ? r::Profile::Development : r::Profile::Shipping;
    out.abi = app::kAbi;
    out.packages[0] = {g_host.dirP, app::kPackages[0].compatibility, app::kPackages[0].delivery};
    if (app::kPackages[1].directory) {
        out.packages[1] = {g_host.dirQ, app::kPackages[1].compatibility, app::kPackages[1].delivery};
    }

#if NOVA_LIBRARY_MANAGED
    if (!entry || reinterpret_cast<NovaLangEntryFn>(entry)(&NovaLangBind, &out.game) != NOVA_LANG_OK) {
        return Status::Incompatible;
    }
#else
    if (entry || !project::BindNative(out.game)) {
        return Status::Incompatible;
    }
#endif
    return Status::Ok;
}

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

void DigestHex(const r::Digest& digest, char (&hex)[65]) noexcept {
    constexpr char kDigits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest.bytes); ++i) {
        hex[i * 2] = kDigits[digest.bytes[i] >> 4];
        hex[i * 2 + 1] = kDigits[digest.bytes[i] & 15];
    }
    hex[64] = 0;
}

bool ValidExtent(int width, int height) noexcept {
    return width > 0 && height > 0 && static_cast<uint64_t>(width) * static_cast<uint64_t>(height) <= SIZE_MAX / 4;
}

Status Reserve(uint32_t width, uint32_t height) noexcept {
    const size_t bytes = size_t{width} * height * 4;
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
    if (!root || !root[0] || !child || !child[0]) {
        return Status::Invalid;
    }
    const int n = snprintf(out, cap, "%s/%s", root, child);
    if (n <= 0 || static_cast<size_t>(n) >= cap) {
        return Status::Capacity;
    }
    return Status::Ok;
}

Status Receipts() noexcept {
    const RuntimeToken runtime = g_host.application.runtime;
    for (uint32_t i = 0; i < kInputCapacity; ++i) {
        InputReceipt receipt{};
        const Status status = TakeInputReceipt(runtime, receipt);
        if (status != Status::Ok) {
            return status == Status::Pending ? Status::Ok : status;
        }
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "NOVA_ANDROID {\"event\":\"receipt\",\"frame\":%" PRIu64 ",\"serial\":%" PRIu64
                            ",\"result\":%u,\"deliveredFrame\":%" PRIu64 "}",
                            g_host.frame, receipt.serial, static_cast<unsigned>(receipt.result),
                            receipt.frame.frameId);
    }
    return Status::Ok;
}

Status Suspend() noexcept {
    g_host.active = false;
    g_host.read = true;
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
    __android_log_print(
        ANDROID_LOG_INFO, kLogTag,
        "NOVA_ANDROID {\"event\":\"state\",\"backend\":\"%s\",\"frame\":%" PRIu64
        ",\"flags\":%d,\"active\":%s,\"suspended\":%s,\"focused\":%s,\"generation\":%" PRIu64
        ",\"pressed\":%" PRIu64 ",\"captured\":%" PRIu64 ",\"width\":%u,\"height\":%u,\"device\":%" PRIu64
        ",\"targetGeneration\":%" PRIu64 ",\"gpuState\":%u,\"vendor\":\"0x%x\",\"adapter\":\"0x%x\"}",
        kBackendName, g_host.frame, flags, Boolean(g_host.active), Boolean(input.suspended), Boolean(input.focused),
        input.generation, input.pressed, input.captured, application.surface.width, application.surface.height,
        gpu.device, application.surface.generation, static_cast<unsigned>(gpu.state), gpu.adapterVendor,
        gpu.adapterDevice);
    return Status::Ok;
}

const char* TickStage(const app::Frame& frame, Status status) noexcept {
    const auto& report = frame.report;
    if (!report.closed) {
        return "no-report";
    }
    if (!report.submitted) {
        RuntimeFailures failures{};
        const auto& last = failures.lastFrame;
        if (QueryFailures(g_host.application.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok &&
            report.token.runtime == failures.token && last.frameId == report.token.frameId && last.status == status) {
            switch (last.point) {
                case FailurePoint::Delivery:
                    return "delivery";
                case FailurePoint::Game:
                    return "game";
                case FailurePoint::Submit:
                    return "submit";
                default:
                    break;
            }
        }
        return "runtime";
    }
    // Validate checks presentation before readback. An unfilled receipt has
    // Unavailable defaults and does not prove that either operation ran.
    const auto& receipt = frame.receipt;
    if (receipt.frame == report.token && receipt.token.runtime == report.token.runtime && receipt.token.value) {
        if (receipt.present == status) {
            return "present";
        }
        if (receipt.present == Status::Ok && g_host.read && receipt.readback == status) {
            return "readback";
        }
    }
    return "post-submit";
}

Status TickFailure(Status status, const app::Frame& frame, const char* stage = nullptr) noexcept {
    if (status == Status::Pending || status == Status::Cancelled || g_host.loggedTickFailure) {
        return status;
    }
    g_host.loggedTickFailure = true;
    const auto& report = frame.report;
    const auto& gpu = frame.gpu;
    const auto& receipt = frame.receipt;
    // Independent of the strict application, surface and present event stream.
    __android_log_print(
        ANDROID_LOG_ERROR, kLogTag,
        "NOVA_TICK_FAILURE backend=%s stage=%s status=%d hostFrame=%" PRIu64 " frame=%" PRIu64
        " entered=%d closed=%d submitted=%d firstError=%d gpuState=%u gpuError=%d gpuSubmitted=%" PRIu64
        " gpuPresented=%" PRIu64 " device=%" PRIu64 " submission=%" PRIu64 " token=%" PRIu64 " present=%d readback=%d",
        kBackendName, stage ? stage : TickStage(frame, status), Result(status), g_host.frame, report.token.frameId,
        report.entered, report.closed, report.submitted, Result(report.firstError), static_cast<unsigned>(gpu.state),
        Result(gpu.lastError), gpu.submitted, gpu.presented, gpu.device, receipt.submission, receipt.token.value,
        Result(receipt.present), Result(receipt.readback));
    return status;
}

Status Present(const app::Frame& frame) noexcept {
    InputState input{};
    const Status queried = QueryInput(g_host.application.runtime, input);
    if (queried != Status::Ok) {
        return TickFailure(queried, frame, "host-input");
    }
    const g::Receipt& receipt = frame.receipt;
    if (receipt.readback != Status::Ok || receipt.width != g_host.application.surface.width ||
        receipt.height != g_host.application.surface.height || receipt.frame != frame.report.token ||
        receipt.token.device != frame.gpu.device ||
        receipt.targetGeneration != g_host.application.surface.generation) {
        return TickFailure(Status::Stale, frame, "host-pixels");
    }
    const size_t offset = (size_t{receipt.height / 2} * receipt.width + receipt.width / 2) * 4;
    const uint8_t* pixel = g_host.pixels + offset;
    char build[65]{};
    char revision[65]{};
    DigestHex(receipt.mount.buildId, build);
    DigestHex(receipt.mount.version.revision, revision);
    const project::Game& game = frame.game;
    __android_log_print(
        ANDROID_LOG_INFO, kLogTag,
        "NOVA_ANDROID {\"event\":\"present\",\"backend\":\"%s\",\"frame\":%" PRIu64
        ",\"width\":%u,\"height\":%u,\"elapsedNs\":%" PRIu64 ",\"mount\":%" PRIu64
        ",\"build\":\"%s\",\"revision\":\"%s\",\"device\":%" PRIu64 ",\"targetGeneration\":%" PRIu64
        ",\"submission\":%" PRIu64 ",\"present\":%" PRIu64 ",\"outfit\":%u,\"desired\":%u"
        ",\"r\":%u,\"g\":%u,\"b\":%u,\"a\":%u,\"managed\":%s,\"sdkCalls\":%" PRIu64 ",\"batched\":%" PRIu64
        ",\"copiedBytes\":%" PRIu64 ",\"managedBytes\":%" PRIu64 ",\"gc0\":%u,\"gc1\":%u,\"gc2\":%u"
        ",\"callbacks\":%" PRIu64 ",\"settled\":%" PRIu64 "}",
        kBackendName, g_host.frame, receipt.width, receipt.height, frame.elapsedNs, receipt.mount.version.mount, build,
        revision, frame.gpu.device, receipt.targetGeneration, receipt.submission, frame.gpu.presented, frame.outfit,
        frame.desired, static_cast<unsigned>(pixel[0]), static_cast<unsigned>(pixel[1]),
        static_cast<unsigned>(pixel[2]), static_cast<unsigned>(pixel[3]), Boolean(game.managed), game.sdkCalls,
        game.batched, game.copiedBytes, game.managedBytes, game.gc[0], game.gc[1], game.gc[2], game.callbacks,
        game.settled);
    return Status::Ok;
}

} // namespace

extern "C" {

int NovaAndroidStop() noexcept;

const char* NovaAndroidBackendName() noexcept {
    return kBackendName;
}

int NovaAndroidStart(void* entry, void* nativeWindow, const char* contentRoot, int width, int height) noexcept {
    if (g_host.started || g_host.stopping || !nativeWindow || !ValidExtent(width, height)) {
        return Result(Status::Invalid);
    }
    if (JoinDir(contentRoot, app::kPackages[0].directory, g_host.dirP, sizeof(g_host.dirP)) != Status::Ok ||
        (app::kPackages[1].directory &&
         JoinDir(contentRoot, app::kPackages[1].directory, g_host.dirQ, sizeof(g_host.dirQ)) != Status::Ok)) {
        return Result(Status::Invalid);
    }
    auto* window = static_cast<ANativeWindow*>(nativeWindow);
    ANativeWindow_acquire(window);

    app::Config config{};
    const Status configured =
        BuildConfig(window, static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, entry, config);
    if (configured != Status::Ok) {
        ANativeWindow_release(window);
        return Result(configured);
    }

    const Status reserved = Reserve(config.surface.width, config.surface.height);
    if (reserved != Status::Ok) {
        ANativeWindow_release(window);
        return Result(reserved);
    }
    g_host.window = window;
    g_host.frame = 0;
    g_host.generation = 1;
    g_host.started = true;
    g_host.stopping = false;
    g_host.stopError = Status::Ok;
    g_host.active = false;
    g_host.lost = false;
    g_host.read = true;
    const Status opened = app::Open(g_host.application, config);
    __android_log_print(
        ANDROID_LOG_INFO, kLogTag,
        "NOVA_ANDROID {\"event\":\"application\",\"backend\":\"%s\",\"appBuildId\":\"%s\",\"runtime\":%u,"
        "\"generation\":%u,\"abi\":%u,\"managed\":%s,\"development\":%s,\"status\":%d}",
        kBackendName, NOVA_LIBRARY_BUILD_ID, g_host.application.runtime.id, g_host.application.runtime.generation,
        config.abi, Boolean(NOVA_LIBRARY_MANAGED != 0), Boolean(NOVA_LIBRARY_DEVELOPMENT != 0), Result(opened));
    if (opened != Status::Ok) {
        // Attach may have failed with a live display. Keep the host in its
        // stopping state if the Activity must continue cleanup on later turns.
        constexpr uint32_t kMaxStopPumps = 1024;
        for (uint32_t i = 0; i < kMaxStopPumps; ++i) {
            if (NovaAndroidStop() != Result(Status::Pending)) {
                break;
            }
        }
    }
    return Result(opened);
}

int NovaAndroidState(int flags, void* nativeWindow, int width, int height) noexcept {
    if (!g_host.started || g_host.stopping || !g_host.application.display || (flags & ~(kActive | kLost | kCancel))) {
        return Result(Status::Invalid);
    }
    app::Application& application = g_host.application;
    const bool active = (flags & ~kCancel) == kActive;
    const bool hasWindow = nativeWindow != nullptr && ValidExtent(width, height);
    const bool windowChanged = hasWindow && nativeWindow != g_host.window;
    const bool resized =
        hasWindow && (application.surface.width != static_cast<uint32_t>(width) ||
                      application.surface.height != static_cast<uint32_t>(height));

    if (!active || windowChanged || resized || g_host.lost || (flags & kCancel)) {
        const Status status = Suspend();
        if (status != Status::Ok) {
            return Result(status);
        }
    }
    if (flags & kLost) {
        g_host.lost = true;
    } else if (hasWindow && (windowChanged || resized || g_host.lost)) {
        const Status mem = Reserve(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        if (mem != Status::Ok) {
            return Result(mem);
        }
        if (g_host.generation == UINT64_MAX) {
            return Result(Status::Capacity);
        }
        ANativeWindow* nextWin = static_cast<ANativeWindow*>(nativeWindow);
        if (nextWin != g_host.window) {
            ANativeWindow_acquire(nextWin);
        }
        g::Surface target = application.surface;
        target.window = nextWin;
        target.width = static_cast<uint32_t>(width);
        target.height = static_cast<uint32_t>(height);
        target.generation = g_host.generation + 1;

        // Replacing the Android surface is not an application restart. Keep
        // the same Runtime, delivery mount, input serials and game session.
        const bool replace = g_host.lost || windowChanged;
        Status changed = replace ? app::Recover(application, target) : Status::Ok;
        if (!replace || (changed == Status::Conflict && !windowChanged)) {
            changed = app::Resize(application, target);
            if (changed == Status::Unavailable) {
                g::Stats gpu{};
                if (g::Inspect(*application.display, gpu) == Status::Ok && gpu.state == g::State::Lost) {
                    changed = app::Recover(application, target);
                }
            }
        }
        if (changed != Status::Ok) {
            if (windowChanged) {
                ANativeWindow_release(nextWin);
            }
            return Result(changed);
        }
        g_host.generation = target.generation;
        if (windowChanged) {
            if (g_host.window) {
                ANativeWindow_release(g_host.window);
            }
            g_host.window = nextWin;
        }
        g_host.lost = false;
    }
    if (active && !g_host.active && !g_host.lost) {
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

int NovaAndroidInput(int kind, int code, int x, int y) noexcept {
    if (!g_host.active || g_host.stopping) {
        return Result(Status::Unavailable);
    }
    if (kind < 0 || kind > 3 || code != kind / 2) {
        return Result(Status::Invalid);
    }
    const InputKind type = static_cast<InputKind>(kind);
    const g::Surface& surface = g_host.application.surface;
    if (type == InputKind::Capture &&
        (x < 0 || y < 0 || static_cast<uint32_t>(x) >= surface.width || static_cast<uint32_t>(y) >= surface.height)) {
        return Result(Status::Invalid);
    }
    const RuntimeToken runtime = g_host.application.runtime;
    InputState input{};
    const Status queried = QueryInput(runtime, input);
    if (queried != Status::Ok) {
        return Result(queried);
    }
    uint64_t serial = 0;
    InputEdge edge{input.generation, type, static_cast<uint32_t>(code), false};
    if (type == InputKind::Capture || type == InputKind::Uncapture) {
        edge.x = x;
        edge.y = y;
        edge.hasPosition = true;
    }
    const Status queued = QueueInput(runtime, edge, serial);
    if (queued == Status::Ok) {
        g_host.read = true;
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "NOVA_ANDROID {\"event\":\"input\",\"frame\":%" PRIu64 ",\"serial\":%" PRIu64
                            ",\"kind\":%d,\"code\":%d,\"x\":%d,\"y\":%d,\"generation\":%" PRIu64 "}",
                            g_host.frame, serial, kind, code, x, y, input.generation);
    }
    return Result(queued);
}

int NovaAndroidTick() noexcept {
    if (!g_host.started || g_host.stopping) {
        return Result(Status::Invalid);
    }
    app::Application& application = g_host.application;
    if (!g_host.active) {
        const Status pumped = Pump(application.runtime);
        return Result(pumped == Status::Ok ? Status::Pending : pumped);
    }
    const bool read = g_host.read;
    const g::Pixels pixels = read ? g::Pixels{g_host.pixels, g_host.capacity} : g::Pixels{};
    app::Frame frame{};
    const Status tick = app::Tick(application, MonotonicNs(), pixels, frame);
    if (tick != Status::Ok) {
        g::Stats gpu{};
        if (g::Inspect(*application.display, gpu) == Status::Ok && gpu.state == g::State::Lost) {
            // A submit that lost the device can still have consumed a game
            // frame. Match the real token before advancing, and never replay it.
            if (frame.report.closed) {
                if (!frame.report.entered || frame.report.token.runtime != application.runtime ||
                    frame.report.token.frameId != g_host.frame + 1) {
                    return Result(TickFailure(Status::Stale, frame, "lost-report"));
                }
                g_host.frame = frame.report.token.frameId;
            }
            g_host.lost = true;
            const Status paused = Suspend();
            if (paused != Status::Ok) {
                return Result(TickFailure(paused, frame, "suspend"));
            }
            // Both paths cancelled pointer capture. Tell the shell to drop
            // the matching finger even if no frame was opened before loss.
            return Result(Status::Cancelled);
        }
        return Result(TickFailure(tick, frame));
    }
    if (!frame.report.entered || !frame.report.closed || !frame.report.submitted ||
        frame.report.token.frameId != g_host.frame + 1 || frame.receipt.present != Status::Ok) {
        return Result(TickFailure(Status::Failed, frame, "host-report"));
    }
    g_host.frame = frame.report.token.frameId;
    const Status receipts = Receipts();
    if (receipts != Status::Ok) {
        return Result(TickFailure(receipts, frame, "input-receipts"));
    }
    g_host.read = frame.outfit != frame.desired && frame.change.phase != r::Phase::Rejected &&
                  frame.change.phase != r::Phase::Cancelled;
    return Result(read ? Present(frame) : Status::Ok);
}

int NovaAndroidStop() noexcept {
    if (!g_host.started) {
        return Result(Status::Ok);
    }
    if (!g_host.stopping) {
        g_host.stopping = true;
        if (g_host.active) {
            const Status suspended = StopInput();
            if (suspended != Status::Ok) {
                g_host.stopError = suspended;
            }
        }
    }
    const Status cleanup = app::Stop(g_host.application);
    // A failed release can leave the application alive. Report the first
    // error once ownership is actually returned, and keep retries possible.
    if (g_host.application.state || g_host.application.display || g_host.application.runtime != RuntimeToken{}) {
        if (cleanup != Status::Ok && cleanup != Status::Pending && g_host.stopError == Status::Ok) {
            g_host.stopError = cleanup;
        }
        return Result(Status::Pending);
    }
    const Status stopped = cleanup == Status::Ok ? g_host.stopError : cleanup;
    if (stopped != Status::Pending) {
        ReleasePixelBuffer();
        if (g_host.window) {
            ANativeWindow_release(g_host.window);
            g_host.window = nullptr;
        }
        const uint64_t finalFrame = g_host.frame;
        ResetHostState();
        const project::Game& game = g_host.application.finalGame;
        __android_log_print(
            ANDROID_LOG_INFO, kLogTag,
            "NOVA_ANDROID {\"event\":\"release\",\"backend\":\"%s\",\"frame\":%" PRIu64
            ",\"status\":%d,\"runtime\":%u,\"display\":%s,\"state\":%s,\"gameFrames\":%" PRIu64
            ",\"callbacks\":%" PRIu64 ",\"settled\":%" PRIu64 ",\"cancelled\":%" PRIu64
            ",\"sourceReferences\":%" PRIu64 "}",
            kBackendName, finalFrame, Result(stopped), g_host.application.runtime.id,
            Boolean(g_host.application.display != nullptr), Boolean(g_host.application.state != nullptr), game.frames,
            game.callbacks, game.settled, game.cancelled, g_host.application.sourceReferences);
    }
    return Result(stopped);
}

} // extern "C"
