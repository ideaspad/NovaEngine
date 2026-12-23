"""Run the actual GameDevice resize and Session frame methods against controlled driver responses."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
import importlib.util


ROOT = Path(__file__).resolve().parents[2]
GAME = ROOT / "shells/android/game"
SPEC = importlib.util.spec_from_file_location("resize_smoke", Path(__file__).with_name("game_smoke.py"))
smoke = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(smoke)

HOST = r"""
#include <stdint.h>
#include <assert.h>
#include "internal/host_frame_wait.hpp"
uint64_t testClockNs = 0;
uint64_t MonotonicNs(void*) { return testClockNs; }
using jlong = int64_t;
using ANativeWindow = int;
enum class Code { Failed, Presented, FrameSlotBusy, NoOutput };
enum class ErrorCode { DeviceLost, Outdated, OutOfCapacity };
struct Error {
    ErrorCode code;
    const char* tag;
    const char* message;
    bool IsOk() const { return false; }
};
template <class T> struct Result {
    bool ok;
    T value;
    Error error{};
    Result(T v) : ok(true), value(v) {}
    Result(Error e) : ok(false), value{}, error(e) {}
    bool IsOk() const { return ok; }
    bool IsErr() const { return !ok; }
    T Value() const { assert(ok); return value; }
    Error GetError() const { assert(!ok); return error; }
};
void Check(Result<bool> result) { assert(result.IsOk()); }
struct Image { bool valid = false; int view = 0; };
struct Extent { uint32_t width, height; };
constexpr int ANDROID_LOG_INFO = 1;
constexpr int ANDROID_LOG_ERROR = 2;
void __android_log_print(int, const char*, const char*, ...) {}
void Report(Error) {}
bool OutOfDate(Error error) { return error.code == ErrorCode::Outdated; }
struct Driver {
    Result<bool> WaitIdle() { return true; }
    int acquired = 0, resize = 0, presents = 0;
    bool lost = false, busy = false, failResize = false, obsolete = false;
    bool full = false, lostOnPoll = false;
    int polls = 0, surfaceCalls = 0;
    struct Token { uint64_t value; };
    uint64_t submitted = 0, completed = 0;
    Token LastSubmittedToken() const { return {submitted}; }
    uint64_t CompletedSubmissionValue() const { return completed; }
    void Poll() { ++polls; if (lostOnPoll) lost = true; }
    bool IsLost() const { return lost; }
    Result<bool> TryReconfigureSwapchain(int, uint32_t, uint32_t) {
        ++resize;
        if (failResize) return Error{ErrorCode::DeviceLost, "mock", "lost"};
        return !busy;
    }
    Result<bool> ResizeSurface(uint32_t, uint32_t) { ++surfaceCalls; return true; }
    Result<bool> ReconfigureSwapchain(int h, uint32_t w, uint32_t t) {
        if (full) {
            ++resize;
            return Error{ErrorCode::OutOfCapacity, "mock", "queue full"};
        }
        return TryReconfigureSwapchain(h, w, t);
    }
    Result<bool> TryAcquireNextImage(int, Image& held) {
        if (lost) return Error{ErrorCode::DeviceLost, "mock", "lost"};
        if (busy) return false;
        if (!held.valid) held = {true, ++acquired};
        return true;
    }
    Result<Image> AcquireNextImage(int) { return Image{true, ++acquired}; }
    Result<bool> Present(int, Image current, int) {
        assert(current.valid);
        if (obsolete) return Error{ErrorCode::Outdated, "mock", "resize"};
        ++presents;
        return true;
    }
};
struct GameDevice {
    enum class ResizeResult { Ready, Pending, Rebuild };
    ANativeWindow* window = nullptr;
    Driver* device = nullptr;
    uint32_t deviceGeneration = 3;
    int chain = 1;
    Image image{};
    Extent extent{10, 10};
    uint32_t resizeWaitFrames = 0;
    Error resizeError{};
    ResizeResult TryResize(ANativeWindow*, uint32_t, uint32_t) noexcept;
    Result<bool> TryAcquire() noexcept;
    void Close() { image = {}; device = nullptr; }
};
// DEVICE
struct App {
    int steps = 0, retries = 0, detached = 0;
    bool IsInitialized() { return true; }
    Result<bool> SetPresentationVfxBackend(int) { return true; }
    void OnDeviceLost() { ++detached; }
    bool blockRender = false;
    void SetOverrideColorView(int) {}
    Code AdvanceFrameWithResult(double) { ++steps; return blockRender ? Code::FrameSlotBusy : Code::Presented; }
    Code RenderFrameWithResult(int) { ++retries; return blockRender ? Code::FrameSlotBusy : Code::Presented; }
    struct Last { unsigned firstErrorStage; Error firstError; };
    Last LastFrameResult() { return {}; }
    int LastSubmissionToken() { return 1; }
};
struct Session {
    GameDevice graphics;
    App app;
    bool interactive = false, retryRender = false, refreshSurface = false;
    jlong previous = 0;
    nova::runtime2d::detail::HostFrameWait frameWait{};
    const char* build = "mock";
    // FRAME
};
int main() {
    Driver driver;
    ANativeWindow window{}, replacement{};
    Session session;
    GameDevice& game = session.graphics;
    game.window = &window;
    game.device = &driver;
    using Resize = GameDevice::ResizeResult;
    assert(game.TryResize(&replacement, 12, 12) == Resize::Rebuild);
    assert(game.TryResize(&window, 0, 12) == Resize::Rebuild);
    assert(driver.resize == 0);
#if defined(NOVA_ANDROID_VULKAN)
    driver.busy = true;
    assert(game.TryResize(&window, 12, 12) == Resize::Pending);
    assert(game.extent.width == 10);
    for (int i = 0; i < 60; ++i) assert(session.Frame(i) == Code::FrameSlotBusy);
    assert(!session.retryRender && session.previous == 0 && driver.acquired == 0 && session.app.steps == 0);
    driver.busy = false;
#else
    driver.full = true;
    driver.submitted = 3;
    assert(game.TryResize(&window, 12, 12) == Resize::Pending);
    for (int i = 0; i < 59; ++i) assert(game.TryResize(&window, 14, 17) == Resize::Pending);
    assert(driver.polls == 60 && driver.resize == 1 && driver.surfaceCalls == 1);
    assert(game.extent.width == 10 && !driver.acquired && !session.app.steps);
    auto timeout = game;
    assert(timeout.TryResize(&window, 14, 17) == Resize::Rebuild);
    assert(driver.resize == 1 && driver.surfaceCalls == 1);
    auto invalid = game;
    driver.lostOnPoll = true;
    assert(invalid.TryResize(&window, 14, 17) == Resize::Rebuild);
    assert(driver.lost && driver.resize == 1 && driver.surfaceCalls == 1);
    driver.lost = driver.lostOnPoll = false;
    driver.completed = driver.submitted;
    auto capacity = game;
    assert(capacity.TryResize(&window, 14, 17) == Resize::Rebuild);
    assert(driver.resize == 2 && driver.surfaceCalls == 2);
    driver.full = false;
#endif
    assert(game.TryResize(&window, 16, 20) == Resize::Ready);
    assert(game.extent.width == 16 && game.extent.height == 20 && game.deviceGeneration == 3);
    driver.failResize = true;
    assert(game.TryResize(&window, 42, 45) == Resize::Rebuild);
    assert(game.extent.width == 16 && game.extent.height == 20);
    driver.failResize = false;
    session.app.blockRender = true;
    assert(session.Frame(61) == Code::FrameSlotBusy);
    assert(game.image.valid && driver.acquired == 1 && session.app.steps == 1);
    assert(game.TryResize(&window, 42, 45) == Resize::Rebuild);
    session.app.blockRender = false;
    assert(session.Frame(62) == Code::Presented);
    assert(session.app.steps == 1 && session.app.retries == 1 && driver.acquired == 1);
    assert(driver.presents == 1 && !game.image.valid && session.interactive);
    driver.obsolete = true;
    assert(session.Frame(63) == Code::NoOutput && session.refreshSurface && !game.image.valid);
    assert(game.TryResize(&window, 18, 22) == Resize::Ready);
    driver.obsolete = false;
    assert(session.Frame(64) == Code::Presented && session.interactive && !session.refreshSurface);
    driver.lost = true;
    assert(session.Frame(65) == Code::Failed && session.app.steps == 3);
    assert(game.TryResize(&window, 16, 20) == Resize::Rebuild);
    // One stall spans acquire and render. Do not reacquire or re-advance the pending frame.
    driver.lost = false;
    session.app.blockRender = true;
    constexpr jlong start = 10000000000ll;
    const auto timedFrame = [&](jlong now) {
        testClockNs = static_cast<uint64_t>(now);
        return session.Frame(now);
    };
    session.frameWait.SetExtent(18, 22);
#if defined(NOVA_ANDROID_VULKAN)
    driver.busy = true;
    for (int i = 0; i < 7; ++i) assert(timedFrame(start + i) == Code::FrameSlotBusy);
    assert(session.app.steps == 3 && !session.retryRender);
    driver.busy = false;
#else
    for (int i = 0; i < 7; ++i) assert(timedFrame(start + i) == Code::FrameSlotBusy);
#endif
    assert(timedFrame(start + 4999999999ll) == Code::FrameSlotBusy);
    for (int i = 0; i < 16; ++i) {
        assert(game.TryResize(&window, 18, 22) == Resize::Ready);
        session.frameWait.SetExtent(18, 22);
    }
    assert(game.TryResize(&replacement, 18, 22) == Resize::Rebuild);
    assert(game.TryResize(&window, 19, 22) == Resize::Rebuild);
    assert(game.image.valid && session.frameWait.Count() == 8u);
    assert(timedFrame(start + 5000000000ll) == Code::Failed);
    assert(session.app.steps == 4 && session.retryRender && game.image.valid && !driver.lost);
    assert(session.frameWait.Expired() && session.frameWait.Count() == 9u);
    auto changed = session.frameWait;
    changed.SetExtent(19, 22);
    assert(!changed.Expired() && !changed.Count() && !changed.ElapsedNs());
    // A new foreground interval starts clean, even if the old draw still needs replay.
    session.Detach();
    assert(session.app.detached == 1 && !game.device && !game.image.valid && session.retryRender);
    assert(!session.interactive && !session.previous && !session.frameWait.Count());
    game.device = &driver;
    assert(timedFrame(start * 2) == Code::FrameSlotBusy);
    for (int i = 1; i < 7; ++i) assert(timedFrame(start * 3 + i) == Code::FrameSlotBusy);
    assert(session.frameWait.Count() == 7u && !session.frameWait.Expired());
    assert(timedFrame(start * 3 + 7) == Code::Failed);
    session.Detach();
    game.device = &driver;
    assert(timedFrame(start * 4 - 1) == Code::FrameSlotBusy);
    assert(session.frameWait.Count() == 1u);
    session.app.blockRender = false;
    assert(timedFrame(start * 4) == Code::Presented);
    assert(!session.retryRender && session.app.steps == 4 && session.frameWait.Count() == 0u);
#if defined(NOVA_ANDROID_VULKAN)
    driver.busy = true;
    for (int i = 0; i < 7; ++i) assert(timedFrame(start * 5 + i) == Code::FrameSlotBusy);
    assert(timedFrame(start * 5 + 5000000000ll) == Code::Failed);
    assert(!game.image.valid && !session.retryRender && session.app.steps == 4 && !driver.lost);
    driver.busy = false;
#endif
    // Repeated pending resize callbacks do not enter Session::Frame.
    session.frameWait.Reset();
    assert(!session.frameWait.Count());
    const auto detached = session.app.detached;
    for (unsigned i = 0; i < 120; ++i) {
        testClockNs = i * 10000000ull;
        assert(session.PendingResize() == 4 && game.device == &driver);
    }
    testClockNs = 4999999999ull;
    assert(session.PendingResize() == 4 && session.app.detached == detached);
    testClockNs = 5000000000ull;
    assert(session.PendingResize() == 2 && session.app.detached == detached + 1);
    assert(!game.device && !session.interactive && !session.frameWait.Count());
    assert(!driver.lost && session.app.steps == 4);
    return 0;
}
"""


MOUNT_HOST = r"""
#include <stdint.h>
#include <assert.h>
enum class ErrorCode { Ok, InvalidState, Bind, Package, Load };
struct Error {
    ErrorCode code{};
    const char* source{};
    const char* message{};
    bool IsOk() const { return code == ErrorCode::Ok; }
};
template<class T> struct Result {
    Error error{};
    Result() = default;
    Result(Error e) : error(e) {}
    bool IsErr() const { return !error.IsOk(); }
    Error GetError() const { return error; }
};
int phase, prepared, mounted, shutdowns, binds, rebinds, loads;
ErrorCode fail, reported;
bool wrongBuild, emptyFailure;
bool Report(Error e) { reported = e.code; return false; }
bool Check(Result<void> r) { return !r.IsErr() || Report(r.GetError()); }
constexpr int ANDROID_LOG_INFO = 1, ANDROID_LOG_ERROR = 2;
void __android_log_write(int, const char*, const char*) {}
using AllocatorContext = int;
int StringView(int id) { return id; }
int MonotonicNs;
struct Graphics {
    struct { int Get() { return 17; } } device;
    int PreferredFormat() { return 1; }
};
namespace runtime2d {
struct ProjectConfig {
    int allocator{}, device{}, *glyphRasterizer{};
    uint32_t width{}, height{};
    float dpr{};
    uint64_t sessionId{};
    int monotonicClockNs{}, colorFormat{}, buildId{};
    bool createOffscreenTarget{};
};
struct Runtime2DApp {
    bool initialized = false;
    bool IsInitialized() const { return initialized; }
    Result<void> RebindDevice(int) { assert(initialized); ++rebinds; return {}; }
    Result<void> InitializeWithPackage(const ProjectConfig&, Result<void>(*mount)(void*,Runtime2DApp&) noexcept,
                                       void* context) {
        assert(phase == 1 && !initialized);
        initialized = true;
        auto result = mount(context, *this);
        if (!result.IsErr()) {
            assert(phase == 3);
            ++loads;
            if (fail == ErrorCode::Load) result = Error{fail};
        }
        if (result.IsErr()) initialized = false;
        return result;
    }
};
}
namespace native {
bool Prepare(runtime2d::ProjectConfig& config) {
    assert(phase == 0);
    ++prepared; phase = 1;
    config.buildId = wrongBuild ? 0 : 77;
    return true;
}
bool Ready(runtime2d::Runtime2DApp& app) {
    assert(app.IsInitialized() && phase == 2);
    ++mounted; phase = 3;
    return fail != ErrorCode::Package;
}
Error PackageError() { return {emptyFailure ? ErrorCode::Ok : fail}; }
void Shutdown() { ++shutdowns; phase = 0; }
}
struct Session {
    Graphics graphics;
    runtime2d::Runtime2DApp app;
    int id{}, font{}, build = 77;
    Result<void> BindEffects() {
        assert(app.IsInitialized() && (phase == 1 || phase == 3));
        ++binds;
        if (phase == 1) phase = 2;
        if (fail == ErrorCode::Bind) return Error{fail};
        return {};
    }
    // MOUNT
};
int main() {
    Session session;
    auto start = [&] { return session.Start(0, 300u, 200u, 1.0f); };
    wrongBuild = true;
    assert(!start() && shutdowns == 1 && binds == 0 && phase == 0);
    wrongBuild = false; fail = ErrorCode::Bind;
    assert(!start() && shutdowns == 2 && reported == fail && mounted == 0);
    fail = ErrorCode::Package;
    assert(!start() && shutdowns == 3 && reported == fail && mounted == 1 && loads == 0);
    emptyFailure = true;
    assert(!start() && shutdowns == 4 && reported == ErrorCode::InvalidState);
    emptyFailure = false; fail = ErrorCode::Load;
    assert(!start() && shutdowns == 5 && reported == fail && loads == 1);
    fail = ErrorCode::Ok;
    assert(start() && prepared == 6 && mounted == 4 && loads == 2 && binds == 5);
    assert(start() && prepared == 6 && mounted == 4 && loads == 2 && binds == 6 && rebinds == 1);
}
"""


class GameResizeTests(unittest.TestCase):
    def test_recovery_needs_new_device_same_session(self):
        logs = ("Native package SHA256=dev\nStartup run=2 gen=1 backend=Vulkan outcome=ready\n"
                "Runtime2D initialized\nPresented unit\nStartup run=2 gen=2 backend=Vulkan outcome=ready\n"
                "Presented unit\n")
        smoke.check_recovery({"buildId": "unit"}, logs)
        for bad in (logs.replace("gen=2", "gen=1"), logs.replace("run=2 gen=2", "run=3 gen=2"),
                    logs.rsplit("Presented", 1)[0], logs + "Runtime2D initialized\n"):
            with self.assertRaises(RuntimeError):
                smoke.check_recovery({"buildId": "unit"}, bad)

    def test_vfx_dispatch_requires_successful_first_dispatch_on_one_device(self):
        report = {"backend": "Vulkan"}
        shown = "I NovaGame: vfx_dispatch_draw generation=1 particles=65 side=128 step=5\n"
        self.assertEqual(smoke.check_vfx_dispatch(report, shown)["particles"], 65)
        for bad in ("", shown + shown, shown.replace("65", "0"), shown.replace("generation=1", "generation=2")):
            with self.assertRaises(RuntimeError):
                smoke.check_vfx_dispatch(report, bad)
        with self.assertRaises(RuntimeError):
            smoke.check_vfx_dispatch({"backend": "GLES3"}, shown)

    def test_vfx_trail_requires_matching_capacity_after_resume(self):
        report = {"backend": "Vulkan"}
        log = "I NovaGame: vfx_dispatch_draw generation=2 particles=1 side=128 step=4"
        trail = log + " first=0 history=32\n"
        result = smoke.check_vfx_dispatch(report, trail, generation=2, history=32)
        self.assertEqual((result["firstStep"], result["historyCapacity"]), (0, 32))
        for bad in (log, trail.replace("=32", "=0"), trail.replace("=32", "=16"),
                    trail.replace("generation=2", "generation=1")):
            with self.assertRaises(RuntimeError):
                smoke.check_vfx_dispatch(report, bad, generation=2, history=32)

    def test_resize_requires_stable_device_and_successful_present(self):
        report = {"buildId": "unit"}
        logs = "Native package SHA256=dev\nswapchain 10x20\nPresented unit\nsurface_resize generation=1 size=20x10\n"
        shown = logs + "Presented unit\n"
        self.assertEqual(smoke.check_resize(report, shown, True)["width"], 20)
        for bad in (logs, shown + "swapchain 20x10", shown.replace("generation=1", "generation=2"),
                    shown + " E NovaGame: failure", shown.replace("size=20x10", "size=10x20")):
            with self.assertRaises(RuntimeError):
                smoke.check_resize(report, bad, True)

    def test_rotation_settings_restored_on_failure(self):
        original = {"accelerometer_rotation": "1", "user_rotation": "2"}
        state = original.copy()

        def adb(shell, provider, op, domain, key, *args):
            self.assertEqual((shell, provider, domain), ("shell", "settings", "system"))
            if op == "get":
                return state[key]
            state[key] = args[0]

        def interrupt(angle):
            self.assertEqual(state["user_rotation"], angle)
            self.assertEqual(state["accelerometer_rotation"], "0")
            raise RuntimeError("interrupted")

        with self.assertRaisesRegex(RuntimeError, "interrupted"):
            smoke.rotate_and_restore(adb, interrupt)
        self.assertEqual(state, original)
        seen = []
        smoke.rotate_and_restore(adb, seen.append)
        self.assertEqual(seen, ["1", "0"])
        self.assertEqual(state, original)

    def test_package_mount_before_reset_and_rollback(self):
        bridge = (GAME / "game_bridge.cpp").read_text(encoding="utf8")
        methods = bridge[bridge.index("    static Result<void> MountPackage("):bridge.index("    Code Frame(jlong now)")]
        self._compile_host(MOUNT_HOST.replace("// MOUNT", methods), ("VULKAN",))

    def test_native_resize_and_acquire(self):
        device = (GAME / "game_device.cpp").read_text(encoding="utf8")
        methods = device[device.index("GameDevice::ResizeResult GameDevice::TryResize"):device.index("void GameDevice::Close")]
        bridge = (GAME / "game_bridge.cpp").read_text(encoding="utf8")
        start = bridge.index("    Code Frame(jlong now)")
        detach = bridge[bridge.index("    void Detach()"):bridge.index("    ~Session()")]
        frame = detach + bridge[start:bridge.index("\n};", start)]
        self._compile_host(HOST.replace("// DEVICE", methods).replace("// FRAME", frame), ("VULKAN", "GLES3"))

    def _compile_host(self, unit, backends):
        compiler = next((path for c in ("cl", "g++", "clang++") if
                         (path := shutil.which(c)) and "emsdk" not in path.lower()), None)
        if not compiler:
            self.skipTest("Host C++ compiler unavailable")
        with tempfile.TemporaryDirectory() as work:
            source = Path(work, "resize.cpp")
            source.write_text(unit, encoding="utf8")
            exe = Path(work, "resize.exe" if os.name == "nt" else "resize")
            for backend in backends:
                with self.subTest(backend=backend):
                    if Path(compiler).stem.lower() == "cl":
                        args = ["/nologo", "/std:c++20", "/W4", "/WX", "/GR-", f"/DNOVA_ANDROID_{backend}",
                                str(source), f"/Fe:{exe}"]
                    else:
                        args = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions",
                                f"-DNOVA_ANDROID_{backend}", str(source), "-o", str(exe)]
                    args.insert(0, ("/I" if Path(compiler).stem.lower() == "cl" else "-I")
                                + str(ROOT / "engine/runtime_2d"))
                    subprocess.run([compiler, *args], cwd=work, check=True)
                    subprocess.run([str(exe)], cwd=work, check=True, timeout=10)
