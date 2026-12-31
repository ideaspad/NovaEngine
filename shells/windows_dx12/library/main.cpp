#include "application.hpp"
#include "packages.hpp"
#include "window.hpp"

#if NOVA_LIBRARY_MANAGED
#include "coreclr_launcher.hpp"
#endif

#include <psapi.h>
#include <stdio.h>
#include <wchar.h>

namespace {
using namespace nova;
namespace g = nova::graphics;
constexpr bool kManaged = NOVA_LIBRARY_MANAGED != 0;
constexpr bool kDevelopment = NOVA_LIBRARY_DEVELOPMENT != 0;

bool SelectPackageDirectory() noexcept {
    // This executable owns the process. Resource paths are relative to it,
    // independent of the directory from which the user launches the game.
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(nullptr, path, 32768);
    if (!size || size >= 32768) {
        return false;
    }
    wchar_t* separator = wcsrchr(path, L'\\');
    if (!separator) {
        return false;
    }
    separator[1] = 0;
    return SetCurrentDirectoryW(path) != 0;
}

bool VmLoaded() noexcept {
    return GetModuleHandleW(L"hostfxr.dll") || GetModuleHandleW(L"coreclr.dll") || GetModuleHandleW(L"clr.dll") ||
           GetModuleHandleW(L"hostpolicy.dll") || GetModuleHandleW(L"mscoree.dll");
}

bool Load(NovaLangGame& game) noexcept {
#if NOVA_LIBRARY_MANAGED
    const coreclr::Result result = coreclr::LoadGame(game);
    if (result.status != NOVA_LANG_OK) {
        fprintf(stderr, "WIN_LOAD status=%u stage=%u detail=%d\n", result.status, static_cast<unsigned>(result.stage),
                result.detail);
        return false;
    }
#else
    if (!project::BindNative(game)) {
        fprintf(stderr, "WIN_LOAD status=%u stage=0 detail=0\n", static_cast<unsigned>(NOVA_LANG_FAILED));
        return false;
    }
#endif
    return VmLoaded() == kManaged && (GetModuleHandleW(L"coreclr.dll") != nullptr) == kManaged;
}

uint64_t FileTicks(FILETIME value) noexcept {
    return (static_cast<uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

struct Cpu {
    uint64_t cycles = 0;
    uint64_t ticks = 0;
    bool cyclesValid = false;
    bool ticksValid = false;

    void Sample() noexcept {
        const HANDLE thread = GetCurrentThread();
        FILETIME creation{};
        FILETIME exit{};
        FILETIME kernel{};
        FILETIME user{};
        cyclesValid = QueryThreadCycleTime(thread, &cycles) != 0;
        ticksValid = GetThreadTimes(thread, &creation, &exit, &kernel, &user) != 0;
        ticks = FileTicks(kernel) + FileTicks(user);
    }
};

void Memory(const char* phase) noexcept {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), memory.cb)) {
        printf("WIN_MEMORY phase=%s rss=%zu peakRss=%zu private=%zu\n", phase, memory.WorkingSetSize,
               memory.PeakWorkingSetSize, memory.PrivateUsage);
    } else {
        printf("WIN_MEMORY phase=%s rss=unavailable peakRss=unavailable private=unavailable\n", phase);
    }
}

void Hex(const uint8_t (&digest)[32], char (&out)[65]) noexcept {
    constexpr char kDigits[] = "0123456789abcdef";
    for (uint32_t i = 0; i != 32; ++i) {
        out[i * 2] = kDigits[digest[i] >> 4];
        out[i * 2 + 1] = kDigits[digest[i] & 15];
    }
    out[64] = 0;
}

struct Sample {
    uint64_t frame = 0;
    uint64_t present = 0;
    uint64_t generation = 0;
    uint64_t submission = 0;
    uint64_t mount = 0;
    uint64_t startNs = 0;
    uint64_t elapsedNs = 0;
    uint64_t tickNs = 0;
    uint64_t cpuNs = 0;
    uint64_t cycles = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t outfit = 0;
    bool readback = false;
    uint64_t sdkCalls = 0;
    uint64_t copiedBytes = 0;
    uint64_t batched = 0;
    uint64_t managedBytes = 0;
    uint64_t batchTicks = 0;
    uint64_t batchFrequency = 0;
    uint64_t emptyTicks = 0;
    uint64_t singleTicks = 0;
    uint64_t callbackTicks = 0;
    uint64_t callbackFrequency = 0;
    uint32_t gc[3]{};

    void Print() const noexcept {
        printf("WIN_SAMPLE frame=%llu present=%llu generation=%llu width=%u height=%u version=%u submission=%llu "
               "mount=%llu startNs=%llu elapsedNs=%llu tickNs=%llu readback=%u gpuNs=unavailable",
               frame, present, generation, width, height, outfit, submission, mount, startNs, elapsedNs, tickNs,
               readback ? 1u : 0u);
        printf(" sdkCalls=%llu copiedBytes=%llu batched=%llu managedBytes=%llu batchTicks=%llu batchFrequency=%llu "
               "emptyTicks=%llu singleTicks=%llu callbackTicks=%llu callbackFrequency=%llu gc0=%u gc1=%u gc2=%u",
               sdkCalls, copiedBytes, batched, managedBytes, batchTicks, batchFrequency, emptyTicks, singleTicks,
               callbackTicks, callbackFrequency, gc[0], gc[1], gc[2]);
        if (cpuNs == UINT64_MAX) {
            printf(" cpuNs=unavailable");
        } else {
            printf(" cpuNs=%llu", cpuNs);
        }
        if (cycles == UINT64_MAX) {
            printf(" cpuCycles=unavailable\n");
        } else {
            printf(" cpuCycles=%llu\n", cycles);
        }
    }
};

// Bounded storage. Do not put synchronous per-frame logging on the measured path.
struct Measurements {
    static constexpr uint32_t kCapacity = 16384;
    Sample samples[kCapacity]{};
    uint32_t size = 0;
    uint64_t dropped = 0;

    void Append(const app::Frame& frame, uint64_t now, uint64_t duration, const Cpu& before, const Cpu& after,
                bool captured) noexcept {
        if (size == kCapacity) {
            ++dropped;
            return;
        }
        const uint64_t cpu = before.ticksValid && after.ticksValid && after.ticks >= before.ticks
                                 ? (after.ticks - before.ticks) * 100
                                 : UINT64_MAX;
        const uint64_t cycles = before.cyclesValid && after.cyclesValid && after.cycles >= before.cycles
                                    ? after.cycles - before.cycles
                                    : UINT64_MAX;
        const g::Receipt& receipt = frame.receipt;
        const project::Game& game = frame.game;
        samples[size++] = {receipt.frame.frameId,
                           frame.gpu.presented,
                           receipt.targetGeneration,
                           receipt.submission,
                           receipt.mount.version.mount,
                           now,
                           frame.elapsedNs,
                           duration,
                           cpu,
                           cycles,
                           receipt.width,
                           receipt.height,
                           frame.outfit,
                           captured,
                           game.sdkCalls,
                           game.copiedBytes,
                           game.batched,
                           game.managedBytes,
                           game.batchTicks,
                           game.batchFrequency,
                           game.emptyTicks,
                           game.singleTicks,
                           game.callbackTicks,
                           game.callbackFrequency,
                           {game.gc[0], game.gc[1], game.gc[2]}};
    }
};

class Readback {
public:
    Readback() noexcept = default;
    ~Readback() noexcept {
        if (m_data) {
            HeapFree(GetProcessHeap(), 0, m_data);
        }
    }
    Readback(const Readback&) = delete;
    Readback& operator=(const Readback&) = delete;

    bool Prepare(const g::Surface& surface, g::Pixels& pixels) noexcept {
        if (!surface.width || !surface.height || surface.width > SIZE_MAX / 4 / surface.height) {
            return false;
        }
        const size_t bytes = static_cast<size_t>(surface.width) * surface.height * 4;
        if (m_capacity < bytes) {
            void* memory =
                m_data ? HeapReAlloc(GetProcessHeap(), 0, m_data, bytes) : HeapAlloc(GetProcessHeap(), 0, bytes);
            if (!memory) {
                return false;
            }
            m_capacity = bytes;
            m_data = static_cast<uint8_t*>(memory);
        }
        pixels = {m_data, bytes};
        return true;
    }

private:
    uint8_t* m_data = nullptr;
    size_t m_capacity = 0;
};

void Present(const app::Frame& frame, const g::Pixels& pixels, uint64_t sequence, uint64_t completedNs) noexcept {
    const g::Receipt& receipt = frame.receipt;
    const uint64_t offset = (static_cast<uint64_t>(receipt.height / 2) * receipt.width + receipt.width / 2) * 4;
    const uint8_t* color = pixels.rgba + offset;
    char revision[65]{};
    char build[65]{};
    Hex(receipt.mount.version.revision.bytes, revision);
    Hex(receipt.mount.buildId.bytes, build);
    printf("WIN_PRESENT frame=%llu present=%llu width=%u height=%u generation=%llu version=%u desired=%u "
           "r=%u g=%u b=%u a=%u device=%llu mount=%llu submission=%llu elapsedNs=%llu edges=%u "
           "event=%llu target=%llu id=%u runtimeGeneration=%u revision=%s build=%s first=%llu effective=%llu "
           "nowNs=%llu doneNs=%llu records=%u uploads=%llu\n",
           receipt.frame.frameId, frame.gpu.presented, receipt.width, receipt.height, receipt.targetGeneration,
           frame.outfit, frame.desired, static_cast<unsigned>(color[0]), static_cast<unsigned>(color[1]),
           static_cast<unsigned>(color[2]), static_cast<unsigned>(color[3]), receipt.token.device,
           receipt.mount.version.mount, receipt.submission, frame.elapsedNs, frame.edges, sequence, receipt.target,
           receipt.frame.runtime.id, receipt.frame.runtime.generation, revision, build, frame.first.frameId,
           frame.change.effective.frameId, frame.nowNs, completedNs, receipt.records, frame.gpu.uploads);
}

Status Rebuild(app::Application& owner, const win32::Window& window, bool restore, bool& changed) noexcept {
    g::Stats before{};
    const Status inspected = g::Inspect(*owner.display, before);
    if (inspected != Status::Ok) {
        return inspected;
    }
    const bool lost = before.state == g::State::Lost;
    if (!lost && before.state != g::State::Ready) {
        return Status::Failed;
    }
    const g::Surface& current = owner.surface;
    if (!lost && !restore && current.width == window.Width() && current.height == window.Height()) {
        return Status::Ok;
    }
    if (current.generation == UINT64_MAX) {
        return Status::Capacity;
    }
    const g::Surface next{window.Handle(), nullptr,        window.Width(),
                          window.Height(), current.target, current.generation + 1};
    const Status result = lost ? app::Recover(owner, next) : app::Resize(owner, next);
    g::Stats after{};
    if (g::Inspect(*owner.display, after) != Status::Ok) {
        return Status::Failed;
    }
    printf("WIN_SURFACE action=%s status=%u generation=%llu width=%u height=%u deviceBefore=%llu deviceAfter=%llu "
           "submitted=%llu present=%llu uploads=%llu\n",
           lost ? "recover" : "resize", static_cast<unsigned>(result), next.generation, next.width, next.height,
           before.device, after.device, after.submitted, after.presented, after.uploads);
    if (result != Status::Ok) {
        return result;
    }
    changed = true;
    return current.generation == next.generation && current.window == next.window && current.width == next.width &&
                   current.height == next.height && after.state == g::State::Ready &&
                   (lost ? before.device != after.device : before.device == after.device)
               ? Status::Ok
               : Status::Failed;
}

bool Valid(const app::Application& owner, const app::Frame& frame, bool captured) noexcept {
    const g::Receipt& receipt = frame.receipt;
    const g::Surface& surface = owner.surface;
    // This project mounts CPU assets. Their directory keeps device zero
    // across GPU replacements. The graphics queue owns a separate generation.
    const resources::Version& content = receipt.mount.version;
    const g::Token& token = receipt.token;
    return frame.report.entered && frame.report.closed && frame.report.submitted &&
           frame.report.token == receipt.frame && receipt.frame.runtime == owner.runtime &&
           content.runtime == owner.runtime && content.mount && content.device == 0 && token.runtime == owner.runtime &&
           token.device && token.device == frame.gpu.device && token.epoch && token.value &&
           receipt.targetGeneration == surface.generation && receipt.target == surface.target &&
           receipt.width == surface.width && receipt.height == surface.height && receipt.present == Status::Ok &&
           (!captured || receipt.readback == Status::Ok);
}

bool CleanStop(RuntimeToken runtime, const FrameReport& report) noexcept {
    // Callback errors also put the runtime into Stopping, even when a
    // callback itself returned Cancelled. Only a requested stop is success.
    RuntimeInfo info{};
    RuntimeFailures failures{};
    return report.closed && report.token.runtime == runtime && report.firstError == Status::Cancelled &&
           QueryRuntime(runtime, info) == Status::Ok && info.stopRequested && info.state == RuntimeState::Stopping &&
           QueryFailures(runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok &&
           failures.first.point == FailurePoint::None;
}

bool AwaitingPublication(const app::Frame& frame) noexcept {
    // A rejected intent may remain desired throughout the retry delay.
    // Only follow an actual candidate to its first published frame.
    using resources::Phase;
    const Phase phase = frame.change.phase;
    return frame.desired != frame.outfit && frame.change.ticket.serial &&
           (phase == Phase::Directory || phase == Phase::Startup || phase == Phase::OnDemand ||
            phase == Phase::Uploading || phase == Phase::Ready);
}

Status Run(app::Application& owner, win32::Window& window, const win32::Clock& clock, Measurements& timings) noexcept {
    g::Stats initial{};
    if (!owner.display || g::Inspect(*owner.display, initial) != Status::Ok || !initial.adapterVendor ||
        !initial.adapterDevice) {
        return Status::Unavailable;
    }
    printf("WIN_START mode=%s profile=%s backend=d3d12 vendor=%u device=%u id=%u runtimeGeneration=%u pid=%lu "
           "vm=%u abi=%u build=%s languageBuild=%s qpcHz=%llu cpuSource=GetThreadTimes "
           "gpuSource=unavailable openNs=%llu\n",
           kManaged ? "managed" : "native", kDevelopment ? "development" : "shipping", initial.adapterVendor,
           initial.adapterDevice, owner.runtime.id, owner.runtime.generation, GetCurrentProcessId(),
           VmLoaded() ? 1u : 0u, app::kAbi, NOVA_LIBRARY_BUILD_ID, NOVA_LANG_BUILD_ID, clock.Frequency(), clock.Now());
    Memory("open");
    Readback readback;
    uint64_t restores = 0;
    uint64_t published = 0;
    uint64_t nextNs = 0;
    uint64_t failedAt = 0;
    bool sample = true;
    bool retry = false;
    for (;;) {
        if (!window.Poll() || !window.Apply(owner.runtime)) {
            fprintf(stderr, "WIN_ERROR stage=events event=%llu\n", window.Sequence());
            return Status::Failed;
        }
        if (window.Closing()) {
            return Status::Ok;
        }
        if (window.Changed()) {
            continue;
        }
        if (!window.Active()) {
            const Status pump = Pump(owner.runtime);
            if (pump != Status::Ok && pump != Status::Pending) {
                return pump;
            }
            fflush(stdout);
            if (!window.Wait(16)) {
                return Status::Failed;
            }
            continue;
        }
        const uint64_t event = window.Sequence();
        const uint64_t stamp = clock.Now();
        if (!sample && event == published && stamp < nextNs) {
            const DWORD delay = static_cast<DWORD>((nextNs - stamp + 999999) / 1000000);
            if (!window.Wait(delay)) {
                return Status::Failed;
            }
            continue;
        }
        bool changed = false;
        const Status surface = Rebuild(owner, window, retry || restores != window.Restores(), changed);
        if (surface == Status::Unavailable || surface == Status::Pending) {
            // DXGI may have released its old buffers before the window changed
            // a second time. Retry with the new measured extent before drawing.
            retry = true;
            if (!failedAt) {
                failedAt = stamp;
            }
            if (stamp - failedAt >= 5000000000ull || !window.Wait(8)) {
                return Status::Unavailable;
            }
            continue;
        }
        if (surface != Status::Ok) {
            return surface;
        }
        restores = window.Restores();
        retry = false;
        sample = sample || changed || event != published || window.Submitted() != window.Received();
        if (window.Changed()) {
            continue;
        }
        g::Pixels pixels{};
        if (sample && !readback.Prepare(owner.surface, pixels)) {
            return Status::Capacity;
        }
        app::Frame frame{};
        Cpu before{};
        Cpu after{};
        before.Sample();
        const uint64_t now = clock.Now();
        const Status result = app::Tick(owner, now, pixels, frame);
        const uint64_t done = clock.Now();
        after.Sample();
        if (!window.Read(owner.runtime)) {
            return Status::Failed;
        }
        if (result == Status::Cancelled && CleanStop(owner.runtime, frame.report)) {
            return Status::Ok;
        }
        if (result == Status::Pending) {
            if (!window.Wait(1)) {
                return Status::Failed;
            }
            continue;
        }
        if (result == Status::Unavailable || (result == Status::Ok && frame.receipt.present == Status::Unavailable)) {
            // The dispatched frame is closed. A later opportunity gets a new
            // frame id, even if it needs to recover the device first.
            printf("WIN_UNAVAILABLE frame=%llu submitted=%u status=%u\n", frame.report.token.frameId,
                   frame.report.submitted ? 1u : 0u, static_cast<unsigned>(result));
            retry = true;
            if (!failedAt) {
                failedAt = stamp;
            }
            if (stamp - failedAt >= 5000000000ull || !window.Wait(8)) {
                return Status::Unavailable;
            }
            continue;
        }
        const bool valid = Valid(owner, frame, sample);
        if (result != Status::Ok || !valid || done < now) {
            const g::Receipt& receipt = frame.receipt;
            fprintf(stderr,
                    "WIN_ERROR stage=tick status=%u valid=%u clockOrdered=%u frame=%llu entered=%u closed=%u "
                    "frameSubmitted=%u "
                    "presentStatus=%u readbackStatus=%u readbackRequested=%u mount=%llu contentDevice=%llu "
                    "tokenDevice=%llu gpuDevice=%llu epoch=%llu fence=%llu target=%llu generation=%llu "
                    "expectedGeneration=%llu width=%u height=%u submitted=%llu presented=%llu\n",
                    static_cast<unsigned>(result), valid ? 1u : 0u, done >= now ? 1u : 0u, frame.report.token.frameId,
                    frame.report.entered ? 1u : 0u, frame.report.closed ? 1u : 0u, frame.report.submitted ? 1u : 0u,
                    static_cast<unsigned>(receipt.present), static_cast<unsigned>(receipt.readback), sample ? 1u : 0u,
                    receipt.mount.version.mount, receipt.mount.version.device, receipt.token.device, frame.gpu.device,
                    receipt.token.epoch, receipt.token.value, receipt.target, receipt.targetGeneration,
                    owner.surface.generation, receipt.width, receipt.height, frame.gpu.submitted, frame.gpu.presented);
            return result == Status::Ok ? Status::Failed : result;
        }
        window.Observe(frame.gpu.presented, frame.gpu.submitted);
        timings.Append(frame, now, done - now, before, after, sample);
        if (sample) {
            Present(frame, pixels, event, done);
            fflush(stdout);
        }
        sample = AwaitingPublication(frame);
        published = event;
        failedAt = 0;
        nextNs = now + 16666667;
    }
}

Status Drain(app::Application& owner, win32::Window& window) noexcept {
    const ULONGLONG start = GetTickCount64();
    bool reported = false;
    bool failed = false;
    for (;;) {
        const Status result = app::Stop(owner);
        if (result != Status::Pending) {
            return failed && result == Status::Ok ? Status::Failed : result;
        }
        if (!window.Poll() || !window.Wait(1)) {
            failed = true;
        }
        if (!reported && GetTickCount64() - start > 5000) {
            fprintf(stderr, "WIN_ERROR stage=drain id=%u runtimeGeneration=%u display=%u\n", owner.runtime.id,
                    owner.runtime.generation, owner.display ? 1u : 0u);
            reported = true;
        }
    }
}
} // namespace

int wmain(int argc, wchar_t**) {
    win32::Clock clock;
    if (argc != 1 || !clock.Start() || !SelectPackageDirectory() || VmLoaded()) {
        return 2;
    }
    app::Config config{};
    if (!Load(config.game)) {
        return 3;
    }
    const uint64_t loadedNs = clock.Now();
    win32::Window window(clock);
    if (!window.Open()) {
        fprintf(stderr, "WIN_ERROR stage=window error=%lu\n", GetLastError());
        if (!window.Close()) {
            fprintf(stderr, "WIN_ERROR stage=close error=%lu\n", GetLastError());
        }
        return 4;
    }
    config.surface = {window.Handle(), nullptr, win32::kWidth, win32::kHeight, 1, 1};
    config.target = resources::Target::Windows;
    config.profile = kDevelopment ? resources::Profile::Development : resources::Profile::Shipping;
    config.abi = app::kAbi;
    config.packages[0] = app::kPackages[0];
    config.packages[1] = app::kPackages[1];
    static Measurements timings{};
    app::Application owner{};
    const Status opened = app::Open(owner, config);
    const Status run = opened == Status::Ok ? Run(owner, window, clock, timings) : opened;
    const Status stop = Drain(owner, window);
    const bool released = !owner.state && !owner.display && owner.runtime == RuntimeToken{} && !owner.sourceReferences;
    const bool closed = released && window.Close();
    const bool ok = opened == Status::Ok && run == Status::Ok && stop == Status::Ok && closed &&
                    window.Received() == window.Submitted() && VmLoaded() == kManaged;
    Memory("stop");
    for (uint32_t i = 0; i < timings.size; ++i) {
        timings.samples[i].Print();
    }
    const project::Game& game = owner.finalGame;
    printf("WIN_STOP ok=%u released=%u closed=%u open=%u run=%u stop=%u frames=%llu callbacks=%llu settled=%llu "
           "cancelled=%llu sdkCalls=%llu copiedBytes=%llu managedBytes=%llu batched=%llu gc0=%u gc1=%u gc2=%u "
           "batchTicks=%llu batchFrequency=%llu emptyTicks=%llu singleTicks=%llu callbackTicks=%llu "
           "callbackFrequency=%llu "
           "sourceReferences=%llu samples=%u dropped=%llu loadedNs=%llu "
           "inputs=%llu receipts=%llu vm=%u\n",
           ok ? 1u : 0u, released ? 1u : 0u, closed ? 1u : 0u, static_cast<unsigned>(opened),
           static_cast<unsigned>(run), static_cast<unsigned>(stop), game.frames, game.callbacks, game.settled,
           game.cancelled, game.sdkCalls, game.copiedBytes, game.managedBytes, game.batched, game.gc[0], game.gc[1],
           game.gc[2], game.batchTicks, game.batchFrequency, game.emptyTicks, game.singleTicks, game.callbackTicks,
           game.callbackFrequency, owner.sourceReferences, timings.size, timings.dropped, loadedNs, window.Submitted(),
           window.Received(), VmLoaded() ? 1u : 0u);
    return ok ? 0 : 5;
}
