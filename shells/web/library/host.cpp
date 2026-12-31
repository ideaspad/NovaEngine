#include "application.hpp"
#include "packages.hpp"

#include <emscripten/emscripten.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

// Both bootstrap adapters expose the same per-module MEMFS object.
// clang-format off
EM_JS(int, NovaWebLoadContent, (unsigned slot, int demand), {
    return Module['FS']['novaLoadContent'](slot, demand);
});
// clang-format on

#if NOVA_LIBRARY_DEVELOPMENT
// The query borrows no Wasm storage. A retained function is invalidated on
// shutdown and a caller receives a new frozen value only when it asks.
// clang-format off
EM_JS(int, NovaWebObserve, (uint32_t runtime, uint32_t generation, double frame, int active, double device,
                            double target, unsigned width, unsigned height, unsigned outfit, unsigned desired), {
    let view = Module['novaWebView'];
    if (!view) {
        if ('novaInspect' in globalThis) return 0;
        view = {live: true};
        view.read = () => view.live ? Object.freeze({
            runtime: view.runtime, generation: view.generation, frame: view.frame, active: view.active,
            device: view.device, targetGeneration: view.target, width: view.width, height: view.height,
            outfit: view.outfit, desired: view.desired
        }) : null;
        Object.defineProperty(globalThis, 'novaInspect', {value: view.read, configurable: true});
        Module['novaWebView'] = view;
    }
    view.runtime = runtime;
    view.generation = generation;
    view.frame = frame;
    view.active = !!active;
    view.device = device;
    view.target = target;
    view.width = width;
    view.height = height;
    view.outfit = outfit;
    view.desired = desired;
    return 1;
});

EM_JS(void, NovaWebEndObservation, (), {
    const view = Module['novaWebView'];
    if (view) {
        view.live = false;
        if (globalThis.novaInspect === view.read) delete globalThis.novaInspect;
        delete Module['novaWebView'];
    }
});
// clang-format on
#endif

namespace {
using namespace nova;
namespace g = nova::graphics;
namespace r = nova::resources;

constexpr int kFocus = 1;
constexpr int kVisible = 2;
constexpr int kLost = 4;
constexpr int kSized = 8;
constexpr int kCancel = 16;
constexpr int kActive = kFocus | kVisible | kSized;

struct Browser {
    app::Application application{};
    uint64_t frame = 0;
    bool started = false;
    bool stopping = false;
    Status stopError = Status::Ok;
    bool active = false;
    bool lost = false;
    bool read = true;
    uint8_t* pixels = nullptr;
    size_t capacity = 0;
#if NOVA_LIBRARY_DEVELOPMENT
    uint32_t outfit = 0;
    uint32_t desired = 0;
#endif
};
Browser browser{};

#if NOVA_LIBRARY_DEVELOPMENT
bool Observe(uint64_t device) noexcept {
    const app::Application& app = browser.application;
    return NovaWebObserve(app.runtime.id, app.runtime.generation, static_cast<double>(browser.frame),
                          browser.active ? 1 : 0, static_cast<double>(device),
                          static_cast<double>(app.surface.generation), app.surface.width, app.surface.height,
                          browser.outfit, browser.desired) != 0;
}
#endif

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

bool Extent(int width, int height) noexcept {
    return width > 0 && height > 0 && static_cast<uint64_t>(width) * static_cast<uint64_t>(height) <= SIZE_MAX / 4;
}

Status Reserve(uint32_t width, uint32_t height) noexcept {
    // Only called with a validated extent, between frames. The last frame
    // borrows no memory from the host after Tick returns.
    const size_t bytes = size_t{width} * height * 4;
    if (bytes <= browser.capacity) {
        return Status::Ok;
    }
    void* replacement = realloc(browser.pixels, bytes);
    if (!replacement) {
        return Status::Capacity;
    }
    browser.pixels = static_cast<uint8_t*>(replacement);
    browser.capacity = bytes;
    return Status::Ok;
}

Status Receipts() noexcept {
    const RuntimeToken runtime = browser.application.runtime;
    for (uint32_t i = 0; i < kInputCapacity; ++i) {
        InputReceipt receipt{};
        const Status status = TakeInputReceipt(runtime, receipt);
        if (status != Status::Ok) {
            return status == Status::Pending ? Status::Ok : status;
        }
        printf("NOVA_WEB {\"event\":\"receipt\",\"nowMs\":%.6f,\"frame\":%" PRIu64 ",\"serial\":%" PRIu64
               ",\"result\":%u,\"deliveredFrame\":%" PRIu64 "}\n",
               emscripten_get_now(), browser.frame, receipt.serial, static_cast<unsigned>(receipt.result),
               receipt.frame.frameId);
    }
    return Status::Ok;
}

Status Suspend() noexcept {
    browser.active = false;
    browser.read = true;
    // Suspending also revokes focus and the old input generation. Merely
    // clearing focus would not reset elapsed time on the first resumed frame.
    const Status status = SetSuspended(browser.application.runtime, true);
    return status == Status::Ok ? Receipts() : status;
}

Status StopInput() noexcept {
    RuntimeInfo info{};
    const Status queried = QueryRuntime(browser.application.runtime, info);
    if (queried != Status::Ok) {
        return queried;
    }
    if (info.state == RuntimeState::Stopping && info.stopRequested) {
        // A failed callback already closed its frame. AdvanceStop owns focus
        // cancellation now. Drain the receipts before the runtime is released.
        browser.active = false;
        return Receipts();
    }
    return Suspend();
}

Status LogState(int flags) noexcept {
    const app::Application& application = browser.application;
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
    if (!Observe(gpu.device)) {
        return Status::Conflict;
    }
#endif
    printf("NOVA_WEB {\"event\":\"state\",\"nowMs\":%.6f,\"frame\":%" PRIu64
           ",\"flags\":%d,\"active\":%s,\"suspended\":%s,\"focused\":%s,\"generation\":%" PRIu64 ",\"pressed\":%" PRIu64
           ",\"captured\":%" PRIu64 ",\"width\":%u,\"height\":%u,\"device\":%" PRIu64 ",\"targetGeneration\":%" PRIu64
           ",\"gpuState\":%u}\n",
           emscripten_get_now(), browser.frame, flags, Boolean(browser.active), Boolean(input.suspended),
           Boolean(input.focused), input.generation, input.pressed, input.captured, application.surface.width,
           application.surface.height, gpu.device, application.surface.generation, static_cast<unsigned>(gpu.state));
    return Status::Ok;
}

Status ChangeSurface(bool resize, uint32_t width, uint32_t height) noexcept {
    app::Application& application = browser.application;
    g::Surface target = application.surface;
    if (resize) {
        if (target.generation == UINT64_MAX) {
            return Status::Capacity;
        }
        const Status memory = Reserve(width, height);
        if (memory != Status::Ok) {
            return memory;
        }
        target.width = width;
        target.height = height;
        ++target.generation;
    }
    const Status status = browser.lost ? app::Recover(application, target) : app::Resize(application, target);
    if (status == Status::Ok) {
        browser.lost = false;
    }
    return status;
}

Status Update(int flags, uint32_t width, uint32_t height) noexcept {
    app::Application& application = browser.application;
    const bool active = (flags & ~kCancel) == kActive;
    const bool resize = application.surface.width != width || application.surface.height != height;
    if (!active || resize || browser.lost || (flags & kCancel)) {
        const Status status = Suspend();
        if (status != Status::Ok) {
            return status;
        }
    }
    if (flags & kLost) {
        // Inspect marks the old device lost even if DOM restoration completes
        // before a future RAF. Never reuse a token from that device.
        browser.lost = true;
    } else if ((flags & kSized) && (resize || browser.lost)) {
        const Status changed = ChangeSurface(resize, width, height);
        if (changed != Status::Ok) {
            return changed;
        }
    }
    if (active && !browser.active) {
        const Status resumed = SetSuspended(application.runtime, false);
        if (resumed != Status::Ok) {
            return resumed;
        }
        const Status focused = SetFocus(application.runtime, true);
        if (focused != Status::Ok) {
            return focused;
        }
        browser.active = true;
    }
    return LogState(flags);
}

Status Present(const app::Frame& frame) noexcept {
    InputState input{};
    const Status queried = QueryInput(browser.application.runtime, input);
    if (queried != Status::Ok) {
        return queried;
    }
    const g::Receipt& receipt = frame.receipt;
    if (receipt.readback != Status::Ok || receipt.width != browser.application.surface.width ||
        receipt.height != browser.application.surface.height || receipt.frame != frame.report.token ||
        receipt.token.device != frame.gpu.device ||
        receipt.targetGeneration != browser.application.surface.generation) {
        return Status::Stale;
    }
    const size_t offset = (size_t{receipt.height / 2} * receipt.width + receipt.width / 2) * 4;
    const uint8_t* pixel = browser.pixels + offset;
    char build[65]{};
    char revision[65]{};
    DigestHex(receipt.mount.buildId, build);
    DigestHex(receipt.mount.version.revision, revision);
    const project::Game& game = frame.game;
    // 'present' counts accepted submissions. The browser composites after
    // returning to its event loop. A screenshot is independent evidence.
    printf("NOVA_WEB {\"event\":\"present\",\"nowMs\":%.6f,\"frame\":%" PRIu64
           ",\"width\":%u,\"height\":%u,\"elapsedNs\":%" PRIu64 ",\"nowNs\":%" PRIu64 ",\"first\":%" PRIu64
           ",\"mount\":%" PRIu64 ",\"build\":\"%s\",\"revision\":\"%s\",\"device\":%" PRIu64
           ",\"targetGeneration\":%" PRIu64 ",\"submission\":%" PRIu64 ",\"present\":%" PRIu64 ",\"token\":%" PRIu64
           ",\"version\":%u,\"outfit\":%u,\"desired\":%u,\"edges\":%u,\"alpha\":%u"
           ",\"r\":%u,\"g\":%u,\"b\":%u,\"a\":%u,\"managed\":%s,\"sdkCalls\":%" PRIu64 ",\"batched\":%" PRIu64
           ",\"copiedBytes\":%" PRIu64 ",\"managedBytes\":%" PRIu64
           ",\"gc0\":%u,\"gc1\":%u,\"gc2\":%u,\"callbacks\":%" PRIu64 ",\"generation\":%" PRIu64 ",\"pressed\":%" PRIu64
           ",\"captured\":%" PRIu64 ",\"settled\":%" PRIu64 ",\"batchTicks\":%" PRIu64 ",\"batchFrequency\":%" PRIu64
           ",\"emptyTicks\":%" PRIu64 ",\"singleTicks\":%" PRIu64 ",\"callbackTicks\":%" PRIu64
           ",\"callbackFrequency\":%" PRIu64 ",\"uploads\":%" PRIu64 ",\"texturePeak\":%" PRIu64
           ",\"stagingPeak\":%" PRIu64 ",\"assetPeak\":%" PRIu64 ",\"changeSerial\":%" PRIu64
           ",\"phase\":%u,\"changeStatus\":%d,\"changeFault\":%u,\"effective\":%" PRIu64 "}\n",
           emscripten_get_now(), browser.frame, receipt.width, receipt.height, frame.elapsedNs, frame.nowNs,
           frame.first.frameId, receipt.mount.version.mount, build, revision, frame.gpu.device,
           receipt.targetGeneration, receipt.submission, frame.gpu.presented, receipt.token.value, frame.outfit,
           frame.outfit, frame.desired, frame.edges, frame.alpha, static_cast<unsigned>(pixel[0]),
           static_cast<unsigned>(pixel[1]), static_cast<unsigned>(pixel[2]), static_cast<unsigned>(pixel[3]),
           Boolean(game.managed), game.sdkCalls, game.batched, game.copiedBytes, game.managedBytes, game.gc[0],
           game.gc[1], game.gc[2], game.callbacks, input.generation, input.pressed, input.captured, game.settled,
           game.batchTicks, game.batchFrequency, game.emptyTicks, game.singleTicks, game.callbackTicks,
           game.callbackFrequency, frame.gpu.uploads, frame.gpu.peakTextures, frame.gpu.peakStaging, frame.cpu.peak,
           frame.change.ticket.serial, static_cast<unsigned>(frame.change.phase), Result(frame.change.result.status),
           static_cast<unsigned>(frame.change.result.fault), frame.change.effective.frameId);
    return Status::Ok;
}

Status Interrupted(Status tick, const app::Frame& frame) noexcept {
    // A trusted loss can arrive during the call, before the DOM event is
    // dispatched. Quarantine or a failed game callback cannot authorize a
    // replacement device. Never replay a game frame that already ran.
    if (tick != Status::Unavailable && tick != Status::Stale && tick != Status::Failed) {
        return tick;
    }
    app::Application& application = browser.application;
    RuntimeInfo info{};
    g::Stats gpu{};
    if (QueryRuntime(application.runtime, info) != Status::Ok || info.state != RuntimeState::Ready ||
        info.stopRequested || g::Inspect(*application.display, gpu) != Status::Ok || gpu.state != g::State::Lost) {
        return tick;
    }
    const FrameReport& report = frame.report;
    if (report.closed) {
        if (!report.entered || report.token.runtime != application.runtime ||
            report.token.frameId != browser.frame + 1) {
            return tick;
        }
        browser.frame = report.token.frameId;
    } else if (report.entered || report.token != FrameToken{} || tick != Status::Unavailable) {
        return tick;
    }
    const Status suspended = Suspend();
    if (suspended != Status::Ok) {
        return suspended;
    }
    browser.lost = true;
    printf("NOVA_WEB {\"event\":\"interrupted\",\"nowMs\":%.6f,\"frame\":%" PRIu64 ",\"device\":%" PRIu64
           ",\"consumed\":%s,\"submitted\":%s,\"status\":%d}\n",
           emscripten_get_now(), browser.frame, gpu.device, Boolean(report.closed), Boolean(report.submitted),
           Result(tick));
    return report.closed ? Status::Cancelled : Status::Pending;
}

Status Step(uint64_t ns) noexcept {
    app::Application& application = browser.application;
    if (!browser.active) {
        const Status pumped = Pump(application.runtime);
        return pumped == Status::Ok ? Status::Pending : pumped;
    }
    const bool read = browser.read;
    const g::Pixels pixels = read ? g::Pixels{browser.pixels, browser.capacity} : g::Pixels{};
    app::Frame frame{};
    const double begin = emscripten_get_now();
    const Status tick = app::Tick(application, ns, pixels, frame);
    const double end = emscripten_get_now();
    if (tick != Status::Ok) {
        return Interrupted(tick, frame);
    }
    if (!frame.report.entered || !frame.report.closed || !frame.report.submitted ||
        frame.report.token.frameId != browser.frame + 1 || frame.receipt.present != Status::Ok) {
        return Status::Failed;
    }
    browser.frame = frame.report.token.frameId;
#if NOVA_LIBRARY_DEVELOPMENT
    browser.outfit = frame.outfit;
    browser.desired = frame.desired;
    if (!Observe(frame.gpu.device)) {
        return Status::Conflict;
    }
#endif
    const project::Game& game = frame.game;
    printf("NOVA_WEB {\"event\":\"sample\",\"nowMs\":%.6f,\"frame\":%" PRIu64 ",\"elapsedNs\":%" PRIu64
           ",\"cpuMs\":%.6f,\"readback\":%s,\"batchTicks\":%" PRIu64 ",\"batchFrequency\":%" PRIu64
           ",\"sdkCalls\":%" PRIu64 ",\"batched\":%" PRIu64 ",\"copiedBytes\":%" PRIu64 ",\"managedBytes\":%" PRIu64
           ",\"gc0\":%u,\"gc1\":%u,\"gc2\":%u,\"emptyTicks\":%" PRIu64 ",\"singleTicks\":%" PRIu64
           ",\"callbackTicks\":%" PRIu64 ",\"callbackFrequency\":%" PRIu64 "}\n",
           end, browser.frame, frame.elapsedNs, end - begin, Boolean(read), game.batchTicks, game.batchFrequency,
           game.sdkCalls, game.batched, game.copiedBytes, game.managedBytes, game.gc[0], game.gc[1], game.gc[2],
           game.emptyTicks, game.singleTicks, game.callbackTicks, game.callbackFrequency);
    const Status inputs = Receipts();
    if (inputs != Status::Ok) {
        return inputs;
    }
    browser.read = frame.outfit != frame.desired && frame.change.phase != r::Phase::Rejected &&
                   frame.change.phase != r::Phase::Cancelled;
    const r::Revision& change = frame.change;
    if (frame.desired != frame.outfit && change.phase == r::Phase::Rejected && change.ticket.serial &&
        change.result.fault == r::Fault::Missing && change.result.file != r::File::None &&
        NovaWebLoadContent(frame.desired, change.result.file == r::File::OnDemand)) {
        // The download can outlive an intent. Retry only the ticket still
        // observed by this frame. Resources revalidates all downloaded bytes.
        const Status retried = app::RetryContent(application, change.ticket.serial);
        if (retried != Status::Ok) {
            return retried;
        }
        browser.read = true;
    }
    return read ? Present(frame) : Status::Ok;
}
} // namespace

// One host per browser module. Calls are synchronous on the window thread.
// Start/State/Input/Tick/Stop return nova::Status. Pending on Tick consumes
// no frame. Cancelled marks a consumed frame interrupted by confirmed loss.
// Stop keeps ownership on Pending and must be retried after yielding.
extern "C" int NovaWebStart(void* entry, int width, int height) noexcept {
    static_assert(sizeof(void*) == 4);
    if (browser.started || browser.stopping || !Extent(width, height)) {
        return Result(Status::Invalid);
    }
    app::Config config{};
    config.surface = {nullptr, "#canvas", static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, 1};
    config.target = r::Target::Web;
    config.profile = NOVA_LIBRARY_DEVELOPMENT ? r::Profile::Development : r::Profile::Shipping;
    config.abi = app::kAbi;
    config.packages[0] = app::kPackages[0];
    config.packages[1] = app::kPackages[1];
#if NOVA_LIBRARY_MANAGED
    if (!entry || reinterpret_cast<NovaLangEntryFn>(entry)(&NovaLangBind, &config.game) != NOVA_LANG_OK) {
        return Result(Status::Incompatible);
    }
#else
    if (entry || !project::BindNative(config.game)) {
        return Result(Status::Incompatible);
    }
#endif
    const Status reserved = Reserve(config.surface.width, config.surface.height);
    if (reserved != Status::Ok) {
        return Result(reserved);
    }
    browser.started = true;
    const Status opened = app::Open(browser.application, config);
    printf("NOVA_WEB {\"event\":\"application\",\"nowMs\":%.6f,\"frame\":0,\"appBuildId\":\"%s\""
           ",\"runtime\":%u,\"generation\":%u,\"abi\":%u,\"status\":%d}\n",
           emscripten_get_now(), NOVA_LIBRARY_BUILD_ID, browser.application.runtime.id,
           browser.application.runtime.generation, config.abi, Result(opened));
    return Result(opened);
}

extern "C" int NovaWebState(int flags, int width, int height) noexcept {
    if (!browser.started || browser.stopping || !browser.application.display ||
        (flags & ~(kActive | kLost | kCancel)) || !Extent(width, height)) {
        return Result(Status::Invalid);
    }
    return Result(Update(flags, static_cast<uint32_t>(width), static_cast<uint32_t>(height)));
}

extern "C" int NovaWebInput(int kind, int code, int x, int y) noexcept {
    if (!browser.active || browser.stopping) {
        return Result(Status::Unavailable);
    }
    // Press and Release share the keyboard mapping. Pointer capture has
    // its own mask and continues to use the primary pointer slot.
    if (kind < 0 || kind > 3 || (kind < 2 ? (code < 0 || code > 11) : code != 1)) {
        return Result(Status::Invalid);
    }
    const InputKind type = static_cast<InputKind>(kind);
    const g::Surface& surface = browser.application.surface;
    if (type == InputKind::Capture &&
        (x < 0 || y < 0 || static_cast<uint32_t>(x) >= surface.width || static_cast<uint32_t>(y) >= surface.height)) {
        return Result(Status::Invalid);
    }
    const RuntimeToken runtime = browser.application.runtime;
    InputState input{};
    const Status queried = QueryInput(runtime, input);
    if (queried != Status::Ok) {
        return Result(queried);
    }
    uint64_t serial = 0;
    const bool pointer = type == InputKind::Capture || type == InputKind::Uncapture;
    const InputEdge edge{input.generation, type, static_cast<uint32_t>(code), false, pointer ? x : 0, pointer ? y : 0,
                         pointer};
    const Status queued = QueueInput(runtime, edge, serial);
    if (queued == Status::Ok) {
        browser.read = true;
        printf("NOVA_WEB {\"event\":\"input\",\"nowMs\":%.6f,\"frame\":%" PRIu64 ",\"serial\":%" PRIu64
               ",\"kind\":%d,\"code\":%d,\"x\":%d,\"y\":%d,\"hasPosition\":%s,\"generation\":%" PRIu64 "}\n",
               emscripten_get_now(), browser.frame, serial, kind, code, edge.x, edge.y, Boolean(edge.hasPosition),
               input.generation);
    }
    return Result(queued);
}

extern "C" int NovaWebTick(double milliseconds) noexcept {
    if (!browser.started || browser.stopping || !(milliseconds >= 0 && milliseconds < 18446744073709.0)) {
        return Result(Status::Invalid);
    }
    return Result(Step(static_cast<uint64_t>(milliseconds * 1000000.0 + 0.5)));
}

extern "C" int NovaWebStop() noexcept {
    if (!browser.started) {
        return Result(Status::Ok);
    }
    if (!browser.stopping) {
        browser.stopping = true;
#if NOVA_LIBRARY_DEVELOPMENT
        NovaWebEndObservation();
#endif
        if (browser.active) {
            const Status suspended = StopInput();
            if (suspended != Status::Ok) {
                browser.stopError = suspended;
                printf("NOVA_WEB {\"event\":\"stopInputError\",\"nowMs\":%.6f,\"frame\":%" PRIu64 ",\"status\":%d}\n",
                       emscripten_get_now(), browser.frame, Result(suspended));
            }
        }
    }
    const Status cleanup = app::Stop(browser.application);
    const Status stopped = cleanup == Status::Ok ? browser.stopError : cleanup;
    if (stopped != Status::Pending) {
        free(browser.pixels);
        browser.pixels = nullptr;
        browser.capacity = 0;
        browser.started = false;
        const project::Game& game = browser.application.finalGame;
        printf("NOVA_WEB {\"event\":\"release\",\"nowMs\":%.6f,\"frame\":%" PRIu64
               ",\"status\":%d,\"runtime\":%u,\"display\":%s,\"state\":%s,\"gameFrames\":%" PRIu64
               ",\"callbacks\":%" PRIu64 ",\"settled\":%" PRIu64 ",\"cancelled\":%" PRIu64
               ",\"sourceReferences\":%" PRIu64 "}\n",
               emscripten_get_now(), browser.frame, Result(stopped), browser.application.runtime.id,
               Boolean(browser.application.display != nullptr), Boolean(browser.application.state != nullptr),
               game.frames, game.callbacks, game.settled, game.cancelled, browser.application.sourceReferences);
    }
    return Result(stopped);
}
