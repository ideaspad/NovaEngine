#include "preview_bridge.hpp"

#include "preview_surface.hpp"

#include <stdio.h>
#include <wchar.h>

#if !NOVA_LIBRARY_DEVELOPMENT || !NOVA_LIBRARY_MANAGED || NOVA_SHIPPING
#error The private source preview requires a managed development application.
#endif

namespace rfload {
namespace {
using nova::Status;
namespace project = nova::project;
using Hook = uint32_t(__cdecl*)(uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t*);
enum class Phase : uint32_t { Prepare = 1, Verify, Displayed, Rejected };

struct Frame {
    Preview& preview;
    const Request& request;
    rfobs::Event event{};
    uint64_t number = 0;
    uint64_t drawLayout = 0;
    bool stageAttempted = false;
    bool staged = false;
    bool useCandidate = false;
    nova::InputEdge routed{};
    uint32_t edges = 0;
    project::FrameOutput output{};
    Receipt receipt{};
    LARGE_INTEGER presentQpc{};
    LARGE_INTEGER frequency{};
};

// Each process owns a single precompiled image. The reverse callback and its
// one-call staging window are available only on the owning thread.
thread_local Hook hook = nullptr;
thread_local Frame* preparing = nullptr;
uint8_t pixels[kWidth * kHeight * 4]{};

bool Notify(Frame& frame, Phase phase, uint64_t& layout) noexcept {
    const Preview& preview = frame.preview;
    return hook && hook(static_cast<uint32_t>(phase), static_cast<uint32_t>(frame.request.verb), frame.request.seq,
                        frame.number, preview.displayedFrame, preview.displayedLayout, &layout) == 0;
}

bool Prepare(Frame& frame) noexcept {
    const uint64_t old = frame.preview.displayedLayout;
    uint64_t layout = old;
    preparing = &frame;
    const bool prepared = Notify(frame, Phase::Prepare, layout);
    preparing = nullptr;
    if (!prepared || layout < old || (layout != old && !frame.staged)) {
        return false;
    }
    // The project rechecks its source snapshot and request generation after
    // the upload. A stale candidate can only fall back to the previous layout.
    frame.drawLayout = layout;
    if (!Notify(frame, Phase::Verify, frame.drawLayout) || !frame.drawLayout ||
        (frame.drawLayout != layout && frame.drawLayout != old)) {
        return false;
    }
    frame.useCandidate = frame.drawLayout != old;
    if (!frame.useCandidate) {
        Discard();
    }
    return true;
}

void Collect(void* context, const nova::InputEdge& edge) noexcept {
    auto& frame = *static_cast<Frame*>(context);
    ++frame.edges;
    frame.routed = edge;
}

Status Play(void* context, const nova::FrameView& view) noexcept {
    auto& frame = *static_cast<Frame*>(context);
    if (view.token.runtime != frame.preview.runtime || view.token.frameId != frame.number ||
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
    return project::Play(frame.preview.game, view, input, frame.output);
}

Status Submit(void* context, nova::FrameToken token) noexcept {
    auto& frame = *static_cast<Frame*>(context);
    const project::FrameOutput& output = frame.output;
    const nova::resources::Key key = project::Texture();
    if (output.guid != key.guid || output.localId != key.localId || !output.count ||
        output.count > project::kMaxSprites || output.outfit) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < output.count; ++i) {
        const project::Sprite& item = output.sprites[i];
        if (item.m01 != 0 || item.m10 != 0 || item.texture || item.m00 <= 0 || item.m11 <= 0) {
            return Status::Invalid;
        }
    }
    const bool refuse = frame.useCandidate && frame.request.verb == Verb::FailPresent;
    if (!Present(token, output, frame.useCandidate, refuse, pixels, sizeof(pixels), frame.receipt)) {
        return refuse ? Status::Unavailable : Status::Failed;
    }
    return QueryPerformanceCounter(&frame.presentQpc) ? Status::Ok : Status::Failed;
}

bool CheckInput(const Frame& frame, const nova::FrameReport& report) noexcept {
    nova::InputReceipt input{};
    if (frame.edges &&
        (nova::TakeInputReceipt(frame.preview.runtime, input) != Status::Ok || input.serial != frame.event.serial ||
         input.frame != report.token || input.result != nova::InputResult::Game)) {
        return false;
    }
    return nova::TakeInputReceipt(frame.preview.runtime, input) == Status::Pending;
}

bool Save(uint64_t frame) noexcept {
    wchar_t path[40]{};
    if (swprintf_s(path, L"%llu.rgba", frame) < 0) {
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
    const Preview& previous = frame.preview;
    const Receipt& receipt = frame.receipt;
    printf("RF_FRAME {\"session\":\"%s\",\"seq\":%llu,\"command\":\"%s\",\"pid\":%lu,"
           "\"applicationBuild\":\"%s\",\"languageBuild\":\"%s\",\"id\":%u,\"runtimeGeneration\":%u,"
           "\"frame\":%llu,\"gameFrames\":%llu,\"width\":%u,\"height\":%u,",
           previous.session, frame.request.seq, Name(frame.request.verb), GetCurrentProcessId(), NOVA_LIBRARY_BUILD_ID,
           NOVA_LANG_BUILD_ID, previous.runtime.id, previous.runtime.generation, frame.number, previous.game.frames,
           kWidth, kHeight);
    printf("\"inputFrame\":%llu,\"inputLayout\":%llu,\"drawLayout\":%llu,\"layout\":%llu,"
           "\"stageAttempted\":%s,\"staged\":%s,\"useCandidate\":%s,\"input\":",
           previous.displayedFrame, previous.displayedLayout, frame.drawLayout, layout, Boolean(frame.stageAttempted),
           Boolean(frame.staged), Boolean(frame.useCandidate));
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
           "\"submitted\":%s,\"presented\":%s,\"readback\":%s,\"presentQpc\":%lld,\"qpcFrequency\":%lld,\"file\":",
           receipt.device, receipt.target, receipt.targetGeneration, receipt.epoch, receipt.value,
           receipt.textureGeneration, receipt.submission, receipt.present, receipt.vendor, receipt.adapter,
           Boolean(receipt.submitted), Boolean(receipt.presented), Boolean(receipt.readback), frame.presentQpc.QuadPart,
           frame.frequency.QuadPart);
    if (receipt.readback) {
        printf("\"%llu.rgba\"", frame.number);
    } else {
        printf("null");
    }
    printf(",\"draws\":[");
    for (uint32_t i = 0; i < frame.output.count; ++i) {
        const project::Sprite& sprite = frame.output.sprites[i];
        printf("%s{\"tag\":%u,\"slot\":%u,\"x\":%.9g,\"y\":%.9g,\"width\":%.9g,\"height\":%.9g,\"rgba\":%u}",
               i ? "," : "", sprite.tag, sprite.texture, sprite.x, sprite.y, sprite.m00, sprite.m11, sprite.rgba);
    }
    printf("]}\n");
    return fflush(stdout) == 0 && !ferror(stdout);
}

bool Render(Frame& frame) noexcept {
    Preview& preview = frame.preview;
    nova::FrameToken token{};
    constexpr uint64_t kStepNs = 16666667;
    if (frame.number > UINT64_MAX / kStepNs ||
        nova::BeginFrame(preview.runtime, {frame.number * kStepNs}, token) != Status::Ok) {
        return false;
    }
    nova::FrameReport report{};
    const Status played = nova::DispatchFrame(preview.runtime, token, {&frame, Play, Submit});
    const Status ended = nova::EndFrame(preview.runtime, token, report);
    if (played != Status::Ok || !report.entered || !report.closed || report.token != token ||
        preview.game.frames != frame.number || !CheckInput(frame, report)) {
        return false;
    }
    const Receipt& receipt = frame.receipt;
    const bool displayed =
        ended == Status::Ok && report.submitted && receipt.submitted && receipt.presented && receipt.readback;
    const bool rejected = ended == Status::Unavailable && frame.request.verb == Verb::FailPresent &&
                          frame.useCandidate && !report.submitted && !receipt.submitted && !receipt.presented &&
                          !receipt.readback && !receipt.epoch && !receipt.value;
    if (!displayed) {
        Discard();
    }
    uint64_t layout = frame.drawLayout;
    if (!Notify(frame, displayed ? Phase::Displayed : Phase::Rejected, layout) ||
        layout != (displayed ? frame.drawLayout : preview.displayedLayout) ||
        (receipt.readback && !Save(frame.number)) || !Report(frame, layout)) {
        return false;
    }
    if (displayed) {
        preview.displayedFrame = frame.number;
        preview.displayedLayout = layout;
    }
    return displayed || rejected;
}
} // namespace

// Bind after GameHost.Bind installs the main-program resolver. The precompiled
// managed image owns this static callback until process exit.
extern "C" __declspec(dllexport) uint32_t __cdecl NovaPreviewBind(uint32_t version, Hook callback) noexcept {
    if (version != 1 || !callback || hook) {
        return NOVA_LANG_INVALID;
    }
    hook = callback;
    return NOVA_LANG_OK;
}

extern "C"
    __declspec(dllexport) uint32_t __cdecl NovaPreviewStage(const uint8_t* png, uint32_t size, uint32_t x, uint32_t y,
                                                            uint32_t width, uint32_t height) noexcept {
    if (!preparing || preparing->stageAttempted) {
        return NOVA_LANG_CONFLICT;
    }
    const Verb verb = preparing->request.verb;
    if (verb != Verb::Open && verb != Verb::Reload && verb != Verb::FailUpload && verb != Verb::FailPresent &&
        verb != Verb::Stale) {
        return NOVA_LANG_INVALID;
    }
    preparing->stageAttempted = true;
    preparing->staged = Stage(png, size, x, y, width, height, verb == Verb::FailUpload);
    return preparing->staged ? NOVA_LANG_OK : NOVA_LANG_FAILED;
}

bool Advance(Preview& preview, rfobs::HiddenWindow& window, const Request& request) noexcept {
    Frame frame{preview, request};
    frame.number = preview.game.frames + 1;
    if (preparing || !window.Pump() || !QueryPerformanceFrequency(&frame.frequency)) {
        return false;
    }
    if (request.verb == Verb::Down || request.verb == Verb::Up) {
        const UINT message = request.verb == Verb::Down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
        if (!window.Send(preview.runtime, message, request.x, request.y, frame.event)) {
            return false;
        }
    }
    if (!Prepare(frame) || !Render(frame)) {
        Discard();
        fprintf(stderr, "Preview failed at request %llu and game frame %llu\n", request.seq, frame.number);
        return false;
    }
    return window.Isolated();
}
} // namespace rfload
