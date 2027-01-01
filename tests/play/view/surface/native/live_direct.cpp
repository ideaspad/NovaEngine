// This private test consumer shares the S2 runtime, art mount, draw decoder
// and teardown. Build as a separate DLL. Keep the original S2 target intact.
#include "../../../edit/desktop/native/live_direct.cpp"

#include <new>

namespace {
constexpr uint32_t kMaxRecords = 65536;

// One owner, protected by the S2 gate. Long RLE streams borrow the same
// texture leases as the short path. Expand them before beginning a frame.
class Rows {
public:
    Rows() = default;
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;
    ~Rows() { Clear(); }

    void Clear() noexcept {
        delete[] m_records;
        m_records = nullptr;
    }

    [[nodiscard]] Status DecodeAll(const uint32_t* words, uint32_t count) noexcept {
        if (!words || !count || count > kMaxRecords) {
            return Status::Invalid;
        }
        if (!m_records) {
            m_records = new (std::nothrow) draw::Sprite[kMaxRecords];
            if (!m_records) {
                return Status::Capacity;
            }
        }
        Frame chunk{};
        for (uint32_t offset = 0; offset < count; offset += chunk.count) {
            const uint32_t remaining = count - offset;
            chunk.count = remaining < kMaxSprites ? remaining : kMaxSprites;
            if (!Expand(chunk, words + kRowWords * offset)) {
                return Status::Invalid;
            }
            for (uint32_t i = 0; i < chunk.count; ++i) {
                m_records[offset + i] = chunk.sprites[i];
            }
        }
        return Status::Ok;
    }

    const draw::Sprite* Data() const noexcept { return m_records; }

private:
    draw::Sprite* m_records = nullptr;
};
Rows expanded;

Status SubmitAll(void* context, nova::FrameToken token) noexcept {
    Frame& frame = *static_cast<Frame*>(context);
    frame.submitted = draw::Draw(*app.surface.display, token, expanded.Data(), frame.count, frame.pixels, frame.receipt);
    return frame.submitted;
}
} // namespace

// Readback always describes the entire Direct target. Never split a long
// stream into separate submissions, which would clear earlier glyphs.
extern "C" __declspec(dllexport) uint32_t __cdecl ViewDraw(const uint32_t* words, uint32_t count, uint8_t* rgba,
                                                         uint64_t bytes, LiveReceipt* receipt) noexcept {
    if (count <= kMaxSprites) {
        return LiveDraw(words, count, rgba, bytes, receipt);
    }
    if (!receipt) {
        return Error(Step::Input);
    }
    *receipt = {};
    Call call;
    if (!call.entered || !app.ready) {
        return Error(Step::State, call.entered ? Status::Conflict : Status::Reentrant);
    }
    if (app.owner != GetCurrentThreadId()) {
        return Error(Step::State, Status::WrongThread);
    }
    if (!rgba || bytes / 4 < uint64_t{app.surface.width} * app.surface.height) {
        return Error(Step::Input);
    }
    const Status decoded = expanded.DecodeAll(words, count);
    if (decoded != Status::Ok) {
        return Error(Step::Input, decoded);
    }
    const Status pumped = nova::Pump(app.runtime);
    if (pumped != Status::Ok) {
        return Error(Step::Pump, pumped);
    }
    Frame frame{};
    frame.count = count;
    frame.pixels = {rgba, bytes};
    const uint64_t now = GetTickCount64() * 1000000ull;
    app.lastNs = now > app.lastNs ? now : app.lastNs + 1;
    nova::FrameToken token{};
    const Status begun = nova::BeginFrame(app.runtime, {app.lastNs}, token);
    if (begun != Status::Ok) {
        return Error(Step::Begin, begun);
    }
    nova::FrameReport report{};
    const Status dispatched = nova::DispatchFrame(app.runtime, token, {&frame, Ready, SubmitAll});
    const Status ended = nova::EndFrame(app.runtime, token, report);
    const draw::Receipt& rc = frame.receipt;
    *receipt = {rc.frame.frameId, rc.device, rc.epoch, rc.completion, rc.adapterVendor, rc.adapterDevice,
                rc.records, rc.drawCalls, report.submitted ? 1u : 0u, rc.readback == Status::Ok ? 1u : 0u,
                rc.present == Status::Ok ? 1u : 0u};
    if (dispatched != Status::Ok) {
        return Error(Step::Dispatch, dispatched);
    }
    if (frame.submitted != Status::Ok) {
        return Error(Step::Submit, frame.submitted);
    }
    if (ended != Status::Ok) {
        return Error(Step::End, ended);
    }
    if (rc.readback != Status::Ok) {
        return Error(Step::Readback, rc.readback);
    }
    if (rc.present != Status::Ok) {
        return Error(Step::Present, rc.present);
    }
    if (!report.entered || !report.closed || !report.submitted || report.token != token || rc.frame != token ||
        rc.version != expanded.Data()[0].texture.version || !rc.device || !rc.epoch || !rc.completion ||
        rc.records != count || !rc.drawCalls) {
        return Error(Step::Receipt, Status::Failed);
    }
    return 0;
}

// The caller has already selected each texel. The top-down DIB is copied
// unscaled to the separate visible HWND. Never touch a screen or foreign DC.
extern "C" __declspec(dllexport) uint32_t __cdecl ViewBlit(HWND hwnd, int32_t width, int32_t height,
                                                         const uint8_t* bgra, int32_t bytes) noexcept {
    Call call;
    if (!call.entered || !app.ready) {
        return Error(Step::State, call.entered ? Status::Conflict : Status::Reentrant);
    }
    if (app.owner != GetCurrentThreadId() || !hwnd || GetWindowThreadProcessId(hwnd, nullptr) != app.owner) {
        return Error(Step::State, Status::WrongThread);
    }
    RECT area{};
    if (hwnd == app.surface.window || !bgra || width <= 0 || height <= 0 || width > INT16_MAX || height > INT16_MAX ||
        int64_t{width} * height * 4 != bytes || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
        !GetClientRect(hwnd, &area) || area.right != width || area.bottom != height) {
        return Error(Step::Input);
    }
    HDC dc = GetDC(hwnd);
    if (!dc) {
        return Error(Step::Present, Status::Unavailable);
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    const DWORD w = static_cast<DWORD>(width);
    const DWORD h = static_cast<DWORD>(height);
    const int copied = SetDIBitsToDevice(dc, 0, 0, w, h, 0, 0, 0, h, bgra, &info, DIB_RGB_COLORS);
    const bool flushed = GdiFlush() != FALSE;
    const bool released = ReleaseDC(hwnd, dc) != 0;
    return copied == height && flushed && released ? 0 : Error(Step::Present, Status::Failed);
}

extern "C" __declspec(dllexport) uint32_t __cdecl ViewClose() noexcept {
    Call call;
    if (!call.entered || (app.owner && app.owner != GetCurrentThreadId())) {
        return Error(Step::State, call.entered ? Status::WrongThread : Status::Reentrant);
    }
    const uint32_t status = app.owner ? Stop() : 0;
    if (!app.owner) {
        expanded.Clear();
    }
    return status;
}
