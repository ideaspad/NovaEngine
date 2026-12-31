// Link the production Win32 entry, window and Runtime. Substitute only the
// application and display to exercise precise retry and delivery boundaries.
#include "application.hpp"
#include "window.hpp"

#include <process.h>
#include <stdio.h>
#include <string.h>

int wmain(int, wchar_t**);

namespace {
using namespace nova;
bool failDelivery = false;
bool checkReceipts = false;
bool checkKeyboard = false;
uint32_t tick = 0;
uint32_t edges = 0;
bool valid = true;
bool settled = false;
uint64_t generation = 0;

void Keys(HWND window, uint32_t count) noexcept {
    for (uint32_t i = 0; i < count; ++i) {
        SendMessageW(window, i % 2 ? WM_KEYUP : WM_KEYDOWN, VK_SPACE, 0);
    }
}

constexpr WPARAM kGameKeys[] = {VK_SPACE, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, 'Z', 'R', VK_RETURN, 'W', 'A', 'S', 'D'};
constexpr uint32_t kGameKeyCount = sizeof(kGameKeys) / sizeof(kGameKeys[0]);

void CollectKey(void*, const InputEdge& edge) noexcept {
    valid &= !edge.injected && !edge.hasPosition && edge.generation == generation &&
             edge.code == edges % kGameKeyCount &&
             edge.kind == (edges < kGameKeyCount ? InputKind::Press : InputKind::Release);
    ++edges;
}

Status RouteKeys(void*, const FrameView& frame) noexcept {
    return RouteInput(frame.token, {nullptr, nullptr, CollectKey});
}

bool Keyboard(win32::Window& window, RuntimeToken runtime) noexcept {
    const HWND hwnd = window.Handle();
    InputState state{};
    if (!window.Apply(runtime) || QueryInput(runtime, state) != Status::Ok || !state.focused) {
        return false;
    }
    generation = state.generation;
    const uint64_t before = window.Sequence();
    SendMessageW(hwnd, WM_KEYDOWN, VK_F2, 0);
    SendMessageW(hwnd, WM_KEYUP, VK_F2, 0);
    for (WPARAM key : kGameKeys) {
        SendMessageW(hwnd, WM_KEYDOWN, key, 0);
        SendMessageW(hwnd, WM_KEYDOWN, key, 1u << 30);
    }
    if (window.Sequence() != before + kGameKeyCount || !window.Apply(runtime) ||
        QueryInput(runtime, state) != Status::Ok || state.pressed != (1u << kGameKeyCount) - 1 || state.captured) {
        return false;
    }
    for (WPARAM key : kGameKeys) {
        SendMessageW(hwnd, WM_KEYUP, key, 0);
    }
    FrameReport report{};
    if (!window.Apply(runtime) || RunHeadlessFrame(runtime, {1}, {nullptr, RouteKeys}, report) != Status::Ok ||
        !window.Read(runtime) || !valid || edges != 2 * kGameKeyCount) {
        return false;
    }
    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
    SendMessageW(hwnd, WM_KEYDOWN, 'D', 0);
    SetFocus(nullptr);
    if (!window.Apply(runtime) || QueryInput(runtime, state) != Status::Ok || state.focused || !state.suspended ||
        state.generation == generation || state.pressed || window.Received() != edges + 2) {
        return false;
    }
    SetFocus(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 1u << 30);
    SendMessageW(hwnd, WM_KEYUP, VK_LEFT, 0);
    SendMessageW(hwnd, WM_KEYUP, 'D', 0);
    return window.Apply(runtime) && QueryInput(runtime, state) == Status::Ok && state.focused && !state.pressed &&
           window.Submitted() == window.Received() && RequestStop(runtime) == Status::Ok &&
           Pump(runtime) == Status::Ok && Release(runtime) == Status::Ok && window.Close();
}

bool CheckInput() noexcept {
    win32::Clock clock;
    win32::Window window(clock);
    const RuntimeConfig config{};
    RuntimeToken runtime{};
    if (!clock.Start() || !window.Open() ||
        CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) != Status::Ok || Start(runtime) != Status::Ok) {
        return false;
    }
    SetFocus(window.Handle());
    if (checkKeyboard) {
        return Keyboard(window, runtime);
    }
    Keys(window.Handle(), kInputCapacity);
    FrameReport report{};
    if (!window.Apply(runtime) || window.Submitted() != kInputCapacity ||
        RunHeadlessFrame(runtime, {1}, {}, report) != Status::Ok) {
        return false;
    }
    // Leave all 64 receipts unread. The first new press should reclaim
    // their slots and succeed immediately, with no duplicate serials.
    Keys(window.Handle(), 2);
    if (!window.Apply(runtime) || window.Received() != kInputCapacity || window.Submitted() != kInputCapacity + 2 ||
        RunHeadlessFrame(runtime, {2}, {}, report) != Status::Ok || !window.Read(runtime)) {
        return false;
    }
    // Deferred input must not block closing or survive into a new session.
    Keys(window.Handle(), kInputCapacity + 1);
    SendMessageW(window.Handle(), WM_CLOSE, 0, 0);
    return window.Apply(runtime) && window.Closing() && window.Submitted() == 2 * kInputCapacity + 2 &&
           window.Received() == window.Submitted() && RequestStop(runtime) == Status::Ok &&
           Pump(runtime) == Status::Ok && Release(runtime) == Status::Ok && window.Close();
}

void Collect(void*, const InputEdge& edge) noexcept {
    if (edges < 66) {
        valid &= !edge.hasPosition && !edge.code && edge.kind == (edges % 2 ? InputKind::Release : InputKind::Press);
    } else if (edges == 66) {
        valid &= edge.hasPosition && edge.code == 1 && edge.kind == InputKind::Capture && edge.x == 73 && edge.y == 17;
    } else {
        valid &= edges == 67 && edge.hasPosition && edge.code == 1 && edge.kind == InputKind::Uncapture &&
                 edge.x == -37 && edge.y == 412;
    }
    valid &= !edge.injected && edge.generation == generation;
    ++edges;
}

Status Play(void*, const FrameView& frame) noexcept {
    InputState state{};
    if (QueryInput(frame.token.runtime, state) != Status::Ok || !state.focused || state.pressed || state.captured) {
        return Status::Failed;
    }
    if (tick == 1) {
        generation = state.generation;
    }
    if (tick == 7 || tick == 8) {
        valid &= state.generation == ++generation;
    }
    return RouteInput(frame.token, {nullptr, nullptr, Collect});
}

Status Submit(void*, FrameToken) noexcept {
    return Status::Ok;
}

Status Deliver(void*, RequestToken request, uint64_t) noexcept {
    return failDelivery ? Status::Cancelled : RequestStop(request.runtime);
}

void Settle(void*, RequestToken, Status status) noexcept {
    valid &= !settled && status == (failDelivery ? Status::Cancelled : Status::Ok);
    settled = true;
}
} // namespace

namespace nova::graphics {
struct Display {};
Status Inspect(Display&, Stats& stats) noexcept {
    stats.state = State::Ready;
    stats.adapterDevice = 1;
    stats.adapterVendor = 1;
    stats.device = 1;
    stats.submitted = tick;
    stats.presented = tick;
    return Status::Ok;
}
} // namespace nova::graphics

namespace nova::project {
bool BindNative(NovaLangGame&) noexcept {
    return true;
}
} // namespace nova::project

namespace nova::app {
Status Open(Application& owner, const Config& config) noexcept {
    static graphics::Display display{};
    owner.display = &display;
    owner.surface = config.surface;
    const RuntimeConfig runtime{};
    if (CreateRuntime(kRuntimeVersion, sizeof(runtime), &runtime, owner.runtime) != Status::Ok ||
        Start(owner.runtime) != Status::Ok) {
        return Status::Failed;
    }
    const HWND window = static_cast<HWND>(owner.surface.window);
    SetFocus(window);
    Keys(window, 66);
    SendMessageW(window, WM_LBUTTONDOWN, 0, MAKELPARAM(73, 17));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(-37, 412));
    return Status::Ok;
}

Status Resize(Application&, const graphics::Surface&) noexcept {
    return Status::Failed;
}

Status Recover(Application&, const graphics::Surface&) noexcept {
    return Status::Failed;
}

Status Tick(Application& owner, uint64_t now, graphics::Pixels pixels, Frame& frame) noexcept {
    // Keep a full runtime queue through multiple warmup opportunities.
    static uint32_t pending = 2;
    if (pending) {
        --pending;
        return Status::Pending;
    }
    ++tick;
    const HWND window = static_cast<HWND>(owner.surface.window);
    FrameToken token{};
    if (tick > 9 || BeginFrame(owner.runtime, {now}, token) != Status::Ok) {
        return Status::Failed;
    }
    const Status played = DispatchFrame(owner.runtime, token, {nullptr, Play, Submit});
    const Status closed = EndFrame(owner.runtime, token, frame.report);
    if (tick == 9) {
        valid &= settled && played == Status::Cancelled && closed == Status::Cancelled && !frame.report.entered;
        return closed;
    }
    if (played != Status::Ok || closed != Status::Ok || graphics::Inspect(*owner.display, frame.gpu) != Status::Ok) {
        return Status::Failed;
    }
    valid &= edges == (tick == 1 ? 64u : 68u);
    valid &= (pixels.rgba != nullptr) == (tick != 3 && tick != 4);
    if (pixels.rgba) {
        memset(pixels.rgba, 0, pixels.bytes);
    }
    graphics::Receipt& receipt = frame.receipt;
    receipt.frame = token;
    receipt.mount.version.runtime = owner.runtime;
    receipt.mount.version.mount = 1;
    receipt.token = {owner.runtime, 1, 1, tick};
    receipt.target = owner.surface.target;
    receipt.targetGeneration = owner.surface.generation;
    receipt.width = owner.surface.width;
    receipt.height = owner.surface.height;
    receipt.present = Status::Ok;
    receipt.readback = Status::Ok;
    frame.desired = 1;
    frame.outfit = tick < 6 ? 0 : 1;
    frame.change.ticket = {owner.runtime, 1, tick < 4 ? 1u : 2u};
    using resources::Phase;
    constexpr Phase kPhases[] = {Phase::Rejected, Phase::Rejected, Phase::Rejected,  Phase::Directory,
                                 Phase::Ready,    Phase::Published, Phase::Published, Phase::Published};
    frame.change.phase = kPhases[tick - 1];
    if (tick == 6) {
        Keys(window, 65);
        SendMessageW(window, WM_CANCELMODE, 0, 0);
    } else if (tick == 7) {
        Keys(window, 129);
    } else if (tick == 8) {
        Keys(window, 1);
        RequestToken request{};
        if (BeginRequest(owner.runtime, {nullptr, Deliver, Settle}, request) != Status::Ok ||
            PostCompletion(request, 1) != Status::Ok) {
            return Status::Failed;
        }
    }
    return Status::Ok;
}

Status Stop(Application& owner) noexcept {
    if (!valid || tick != 9 || !settled || Pump(owner.runtime) != Status::Ok || Release(owner.runtime) != Status::Ok) {
        return Status::Failed;
    }
    owner.display = nullptr;
    owner.runtime = {};
    printf("WIN_FLOW verified\n");
    return Status::Ok;
}
} // namespace nova::app

// The desktop stays associated until the GUI thread (including any
// system-created helper windows) has terminated. Never switch desktops.
static unsigned __stdcall RunWindow(void* context) noexcept {
    if (!SetThreadDesktop(static_cast<HDESK>(context))) {
        fprintf(stderr, "private desktop failed %lu\n", GetLastError());
        return 10;
    }
    if (checkReceipts || checkKeyboard) {
        return CheckInput() ? 0u : 12u;
    }
    return static_cast<unsigned>(wmain(1, nullptr));
}

int main(int argc, char** argv) {
    failDelivery = argc == 2 && strcmp(argv[1], "error") == 0;
    checkReceipts = argc == 2 && strcmp(argv[1], "receipts") == 0;
    checkKeyboard = argc == 2 && strcmp(argv[1], "keyboard") == 0;
    wchar_t name[64]{};
    swprintf_s(name, L"NovaWindowFlow-f09-%lu", GetCurrentProcessId());
    constexpr DWORD kAccess = DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS;
    const HDESK desktop = CreateDesktopW(name, nullptr, nullptr, 0, kAccess, nullptr);
    if (!desktop) {
        return 10;
    }
    const HANDLE thread = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, RunWindow, desktop, 0, nullptr));
    DWORD result = 0;
    if (!thread || WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0 || !GetExitCodeThread(thread, &result) ||
        !CloseHandle(thread) || !CloseDesktop(desktop)) {
        return 11;
    }
    return static_cast<int>(result);
}
