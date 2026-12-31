#include "coreclr_launcher.hpp"
#include "hidden_window.hpp"
#include "preview_surface.hpp"
#include "project.hpp"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#if !NOVA_FIXED_FIXTURE || !NOVA_LIBRARY_MANAGED || NOVA_SHIPPING
#error This executable is only for the fixed source-versus-package acceptance run.
#endif

namespace rfload {
namespace {
using nova::Status;
namespace project = nova::project;
constexpr uint32_t kWidth = 960;
constexpr uint32_t kHeight = 540;
constexpr uint64_t kSegment = 13;
constexpr uint64_t kFrames = 7 * kSegment;
constexpr uint64_t kStepNs = 125000000;

struct Host {
    const char* session = nullptr;
    nova::RuntimeToken runtime{};
    nova::resources::ServiceConfig resources{};
    bool owns = false;
    project::Game game{};
    uint64_t layout = 0;
    LARGE_INTEGER frequency{};
};

struct Frame {
    Host& host;
    uint64_t number;
    const char* command = nullptr;
    rfobs::Event event{};
    nova::InputEdge routed{};
    uint32_t edges = 0;
    bool stageAttempted = false;
    bool staged = false;
    project::FrameOutput output{};
    Receipt receipt{};
    LARGE_INTEGER presentQpc{};
    uint64_t timeNs = 0;
    uint64_t elapsedNs = 0;
};

// One managed assembly and one owner thread for the lifetime of the process.
// The game can provide a PNG only during a scheduled load, never during Play.
using Load = uint32_t(__cdecl*)(uint64_t);
thread_local Load load = nullptr;
thread_local Frame* loading = nullptr;
uint8_t pixels[kWidth * kHeight * 4]{};

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& host = *static_cast<Host*>(context);
    if (stage != nova::Stage::Start && !host.owns) {
        return Status::Ok;
    }
    // The empty renderer store does not represent a source snapshot or a pack.
    // The precompiled game owns the corresponding reader in each variant.
    return nova::resources::ResourceService(&host.resources, runtime, stage, host.owns);
}

bool StartHost(Host& host, rfobs::HiddenWindow& window) noexcept {
    NovaLangGame table{};
    const nova::coreclr::Result loaded = nova::coreclr::LoadGame(table);
    if (loaded.status != NOVA_LANG_OK || !load) {
        fprintf(stderr, "CoreCLR status=%u stage=%u detail=%d\n", loaded.status, static_cast<unsigned>(loaded.stage),
                loaded.detail);
        return false;
    }
    const nova::RuntimeConfig config{&host, Lifecycle};
    return QueryPerformanceFrequency(&host.frequency) && window.Open(kWidth, kHeight) &&
           nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, host.runtime) == Status::Ok &&
           nova::Start(host.runtime) == Status::Ok && host.owns && host.resources.store &&
           Open(window.Handle(), kWidth, kHeight, host.runtime, *host.resources.store) &&
           project::Attach(host.game, host.runtime, table) == Status::Ok &&
           nova::SetFocus(host.runtime, true) == Status::Ok && window.Isolated();
}

bool StopHost(Host& host, rfobs::HiddenWindow& window) noexcept {
    if (!host.runtime.id) {
        return window.Close();
    }
    bool ok = true;
    if (host.game.session.registration) {
        const Status stopped = project::Stop(host.game);
        ok = stopped == Status::Ok || stopped == Status::Pending;
    }
    if (host.resources.store) {
        Discard();
        ok = Close() && ok;
    }
    if (nova::RequestStop(host.runtime) != Status::Ok) {
        return false;
    }
    const ULONGLONG start = GetTickCount64();
    do {
        const Status status = nova::Pump(host.runtime);
        nova::RuntimeInfo info{};
        if (nova::QueryRuntime(host.runtime, info) != Status::Ok) {
            return false;
        }
        ok = (status == Status::Ok || status == Status::Pending) && window.Pump() && ok;
        if (host.game.session.registration) {
            const Status stopped = project::Stop(host.game);
            ok = (stopped == Status::Ok || stopped == Status::Pending) && ok;
        }
        if (info.state == nova::RuntimeState::Stopped && !host.game.session.registration) {
            return !host.owns && !host.resources.store && info.cleanupError == Status::Ok &&
                   nova::Release(host.runtime) == Status::Ok && window.Close() && ok;
        }
        Sleep(1);
    } while (GetTickCount64() - start < 30000);
    return false;
}

bool Prepare(Frame& frame, rfobs::HiddenWindow& window) noexcept {
    const uint64_t step = (frame.number - 1) % kSegment;
    if (!step) {
        frame.command = frame.number == 1 ? "OPEN" : "RELOAD";
        loading = &frame;
        const uint32_t outcome = load(frame.number);
        loading = nullptr;
        // The game decides whether it retained the last valid view or supplied a replacement.
        // Never manufacture a successful load from the schedule alone.
        if (outcome == 0 && !frame.stageAttempted && frame.host.layout) {
            return true;
        }
        return outcome == 1 && frame.staged;
    }

    constexpr int kPoints[] = {760, 780, 240, 720};
    if (step <= 8) {
        const bool down = (step % 2) != 0;
        frame.command = down ? "DOWN" : "UP";
        return window.Send(frame.host.runtime, down ? WM_LBUTTONDOWN : WM_LBUTTONUP, kPoints[(step - 1) / 2], 270,
                           frame.event);
    }
    frame.command = "TICK";
    return true;
}

void Collect(void* context, const nova::InputEdge& edge) noexcept {
    auto& frame = *static_cast<Frame*>(context);
    ++frame.edges;
    frame.routed = edge;
}

Status Play(void* context, const nova::FrameView& view) noexcept {
    auto& frame = *static_cast<Frame*>(context);
    if (view.token.runtime != frame.host.runtime || view.token.frameId != frame.number ||
        nova::RouteInput(view.token, {&frame, nullptr, Collect}) != Status::Ok ||
        frame.edges != (frame.event.serial ? 1u : 0u)) {
        return Status::Failed;
    }
    const nova::InputEdge& edge = frame.routed;
    const nova::InputEdge& expected = frame.event.edge;
    if (frame.edges &&
        (!edge.injected || !edge.hasPosition || edge.generation != expected.generation || edge.code != expected.code ||
         edge.kind != expected.kind || edge.x != expected.x || edge.y != expected.y)) {
        return Status::Failed;
    }
    project::FrameInput input{&frame.routed, frame.edges, {}, 0, kWidth, kHeight};
    if (nova::QueryInput(view.token.runtime, input.state) != Status::Ok) {
        return Status::Failed;
    }
    frame.timeNs = view.monotonicNs;
    frame.elapsedNs = view.elapsedNs;
    return project::Play(frame.host.game, view, input, frame.output);
}

Status Submit(void* context, nova::FrameToken token) noexcept {
    auto& frame = *static_cast<Frame*>(context);
    const project::FrameOutput& output = frame.output;
    // The exported draw list describes screen-space rectangles. Reject any other transform.
    if (!output.count || output.count > project::kMaxSprites || output.outfit) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < output.count; ++i) {
        const project::Sprite& item = output.sprites[i];
        if (item.m01 != 0 || item.m10 != 0 || item.texture || item.m00 <= 0 || item.m11 <= 0) {
            return Status::Invalid;
        }
    }
    return Present(token, output, frame.staged, false, pixels, sizeof(pixels), frame.receipt) &&
                   QueryPerformanceCounter(&frame.presentQpc)
               ? Status::Ok
               : Status::Failed;
}

bool CheckInput(const Frame& frame, nova::FrameToken token) noexcept {
    nova::InputReceipt input{};
    if (frame.edges &&
        (nova::TakeInputReceipt(frame.host.runtime, input) != Status::Ok || input.serial != frame.event.serial ||
         input.frame != token || input.result != nova::InputResult::Game)) {
        return false;
    }
    return nova::TakeInputReceipt(frame.host.runtime, input) == Status::Pending;
}

bool Save(uint64_t frame) noexcept {
    wchar_t path[48]{};
    if (swprintf_s(path, L"readbacks\\%llu.rgba", frame) < 0) {
        return false;
    }
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD bytes = 0;
    const BOOL written = WriteFile(file, pixels, static_cast<DWORD>(sizeof(pixels)), &bytes, nullptr);
    return CloseHandle(file) && written && bytes == sizeof(pixels);
}

const char* Boolean(bool value) noexcept {
    return value ? "true" : "false";
}

bool Report(const Frame& frame, uint64_t layout) noexcept {
    const Host& host = frame.host;
    const Receipt& receipt = frame.receipt;
    printf("RF_FRAME {\"session\":\"%s\",\"seq\":%llu,\"command\":\"%s\",\"pid\":%lu,"
           "\"applicationBuild\":\"%s\",\"languageBuild\":\"%s\",\"id\":%u,\"runtimeGeneration\":%u,"
           "\"frame\":%llu,\"gameFrames\":%llu,\"width\":%u,\"height\":%u,\"timeNs\":%llu,\"elapsedNs\":%llu,",
           host.session, frame.number, frame.command, GetCurrentProcessId(), NOVA_LIBRARY_BUILD_ID, NOVA_LANG_BUILD_ID,
           host.runtime.id, host.runtime.generation, frame.number, host.game.frames, kWidth, kHeight, frame.timeNs,
           frame.elapsedNs);
    // Advance stops on the first failed presentation, so frame N always saw frame N-1.
    printf("\"inputFrame\":%llu,\"inputLayout\":%llu,\"drawLayout\":%llu,\"layout\":%llu,"
           "\"stageAttempted\":%s,\"staged\":%s,\"useCandidate\":%s,\"input\":",
           frame.number - 1, host.layout, layout, layout, Boolean(frame.stageAttempted), Boolean(frame.staged),
           Boolean(frame.staged));
    if (frame.edges) {
        const nova::InputEdge& edge = frame.routed;
        printf("{\"message\":%u,\"serial\":%llu,\"generation\":%llu,\"x\":%d,\"y\":%d,"
               "\"code\":%u,\"kind\":%u,\"hasPosition\":%s,\"injected\":%s,\"result\":\"game\"}",
               frame.event.message, frame.event.serial, edge.generation, edge.x, edge.y, edge.code,
               static_cast<uint32_t>(edge.kind), Boolean(edge.hasPosition), Boolean(edge.injected));
    } else {
        printf("null");
    }
    printf(",\"device\":%llu,\"target\":%llu,\"targetGeneration\":%llu,\"epoch\":%llu,\"value\":%llu,"
           "\"textureGeneration\":%llu,\"submission\":%llu,\"present\":%llu,\"vendor\":%u,\"adapter\":%u,"
           "\"submitted\":%s,\"presented\":%s,\"readback\":%s,\"presentQpc\":%lld,\"qpcFrequency\":%lld,"
           "\"file\":\"%llu.rgba\",\"draws\":[",
           receipt.device, receipt.target, receipt.targetGeneration, receipt.epoch, receipt.value,
           receipt.textureGeneration, receipt.submission, receipt.present, receipt.vendor, receipt.adapter,
           Boolean(receipt.submitted), Boolean(receipt.presented), Boolean(receipt.readback), frame.presentQpc.QuadPart,
           host.frequency.QuadPart, frame.number);
    for (uint32_t i = 0; i < frame.output.count; ++i) {
        const project::Sprite& sprite = frame.output.sprites[i];
        printf("%s{\"tag\":%u,\"slot\":%u,\"x\":%.9g,\"y\":%.9g,\"width\":%.9g,\"height\":%.9g,\"rgba\":%u}",
               i ? "," : "", sprite.tag, sprite.texture, sprite.x, sprite.y, sprite.m00, sprite.m11, sprite.rgba);
    }
    printf("]}\n");
    return fflush(stdout) == 0 && !ferror(stdout);
}

bool Advance(Frame& frame, rfobs::HiddenWindow& window) noexcept {
    Host& host = frame.host;
    if (!window.Pump() || !Prepare(frame, window)) {
        return false;
    }
    nova::FrameToken token{};
    const uint64_t timeNs = (frame.number - 1) * kStepNs;
    if (nova::BeginFrame(host.runtime, {timeNs}, token) != Status::Ok) {
        return false;
    }
    nova::FrameReport report{};
    const Status played = nova::DispatchFrame(host.runtime, token, {&frame, Play, Submit});
    const Status closed = nova::EndFrame(host.runtime, token, report);
    const Receipt& receipt = frame.receipt;
    if (played != Status::Ok || closed != Status::Ok || !report.entered || !report.closed || report.token != token ||
        !report.submitted || !receipt.submitted || !receipt.presented || !receipt.readback || frame.timeNs != timeNs ||
        frame.elapsedNs != (timeNs ? kStepNs : 0) || host.game.frames != frame.number || !CheckInput(frame, token) ||
        !window.Isolated()) {
        return false;
    }
    const uint64_t layout = host.layout + (frame.staged ? 1 : 0);
    if (!Save(frame.number) || !Report(frame, layout)) {
        return false;
    }
    host.layout = layout;
    return true;
}

bool Hex(const char* item, size_t length) noexcept {
    return strlen(item) == length && strspn(item, "0123456789abcdef") == length;
}

bool Ready() noexcept {
    // The launcher attaches the child to its accounting job and closes its
    // write end. No command, coordinate or mode may be supplied by this pipe.
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (GetFileType(input) != FILE_TYPE_PIPE) {
        return false;
    }
    uint8_t byte = 0;
    DWORD count = 0;
    const BOOL read = ReadFile(input, &byte, sizeof(byte), &count, nullptr);
    return read ? count == 0 : GetLastError() == ERROR_BROKEN_PIPE;
}
} // namespace

extern "C" __declspec(dllexport) uint32_t __cdecl NovaPackBind(Load callback) noexcept {
    if (!callback || load) {
        return NOVA_LANG_INVALID;
    }
    load = callback;
    return NOVA_LANG_OK;
}

extern "C" __declspec(dllexport) uint32_t __cdecl NovaPackImage(const uint8_t* png, uint32_t size, uint32_t x,
                                                                uint32_t y, uint32_t width, uint32_t height) noexcept {
    if (!loading || loading->stageAttempted) {
        return NOVA_LANG_CONFLICT;
    }
    loading->stageAttempted = true;
    loading->staged = Stage(png, size, x, y, width, height, false);
    return loading->staged ? NOVA_LANG_OK : NOVA_LANG_FAILED;
}

int Run(char** argv) noexcept {
    if (!Hex(argv[1], 64) || !Hex(argv[2], 64) || !Hex(argv[3], 64) || !Hex(argv[4], 32) || !Ready() ||
        !SetEnvironmentVariableA("NOVA_FIXTURE_A", argv[1]) || !SetEnvironmentVariableA("NOVA_FIXTURE_B", argv[2]) ||
        !SetEnvironmentVariableA("NOVA_FIXTURE_INVALID", argv[3]) ||
        !SetEnvironmentVariableA("NOVA_FIXTURE_SESSION", argv[4])) {
        return 2;
    }
    rfobs::HiddenWindow window;
    Host host{argv[4]};
    bool ok = StartHost(host, window);
    for (uint64_t number = 1; ok && number <= kFrames; ++number) {
        Frame frame{host, number};
        ok = Advance(frame, window);
    }
    if (!StopHost(host, window) || !ok) {
        // Initial content failures already have the managed RF_ERROR. Never
        // follow an incomplete run with a successful close receipt.
        return 3;
    }
    printf("RF_REPLY {\"session\":\"%s\",\"seq\":%llu,\"command\":\"CLOSE\",\"ok\":true,\"reason\":null}\n",
           host.session, kFrames + 1);
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 4;
}
} // namespace rfload

int main(int argc, char** argv) {
    return argc == 5 ? rfload::Run(argv) : 2;
}
