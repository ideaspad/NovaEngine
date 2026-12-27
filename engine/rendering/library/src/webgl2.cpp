#include "graphics_internal.hpp"

#include "backends/webgl2/webgl2_device.hpp"

#include <emscripten/em_js.h>
#include <emscripten/html5_webgl.h>

namespace nova::graphics::detail {
namespace {

using Device = rhi::webgl2::WebGL2Device;
using Context = EMSCRIPTEN_WEBGL_CONTEXT_HANDLE;

// Two selectors may name the same canvas. Keep its identity until teardown,
// even if the host replaces the DOM node or restores between two owner polls.
// clang-format off
EM_JS(int, NovaGraphicsClaimCanvas, (const char* selector, const void* owner), {
    if (typeof document == 'undefined') {
        return 0;
    }
    let canvas;
    try {
        canvas = document.querySelector(UTF8ToString(selector));
    } catch (e) {
        return -1;
    }
    if (!canvas || canvas.tagName != 'CANVAS') {
        return 0;
    }
    const key = Symbol.for('nova.graphics.webgl2.owner');
    if (canvas[key]) {
        return -2;
    }
    const record = { canvas, lost: false, shutdown: null };
    record.onLoss = function(event) {
        if (event.isTrusted && event.target === canvas) {
            event.preventDefault();
            record.lost = true;
            record.shutdown = null;
        }
    };
    canvas.addEventListener('webglcontextlost', record.onLoss);
    canvas[key] = record;
    const claims = Module['novaCanvasClaims'] || (Module['novaCanvasClaims'] = new Map());
    claims.set(owner, record);
    return 1;
});

EM_JS(int, NovaGraphicsOwnsCanvas, (const void* owner, const char* selector), {
    const record = Module['novaCanvasClaims'].get(owner);
    if (!record || record.lost || !record.canvas.isConnected || !GLctx || GLctx.canvas !== record.canvas) {
        return 0;
    }
    try {
        return document.querySelector(UTF8ToString(selector)) === record.canvas;
    } catch (e) {
        return 0;
    }
});

EM_JS(int, NovaGraphicsCanvasLost, (const void* owner), {
    return Module['novaCanvasClaims'].get(owner).lost ? 1 : 0;
});

// Independent of RHI submission fences. A failure can leave issued work
// without a token, so the marker covers the whole abandoned command stream.
EM_JS(int, NovaGraphicsPollShutdown, (const void* owner, uintptr_t handle), {
    const record = Module['novaCanvasClaims'].get(owner);
    if (!record || !GL.currentContext || GL.currentContext.handle !== handle ||
        !GLctx || GLctx.canvas !== record.canvas) {
        return 0;
    }
    const gl = GLctx;
    try {
        if (record.lost || gl.isContextLost()) {
            record.lost = true;
            record.shutdown = null;
            return 1;
        }
        const fence = record.shutdown;
        if (!fence) {
            const sync = gl.fenceSync(0x9117, 0); // SYNC_GPU_COMMANDS_COMPLETE
            if (sync) {
                record.shutdown = { gl, sync, failed: false };
                gl.flush();
            }
            return 0;
        }
        if (fence.gl !== gl) {
            return 0;
        }
        const status = fence.failed ? 0 : gl.clientWaitSync(fence.sync, 0, 0);
        if (status === 0x911B) { // TIMEOUT_EXPIRED
            return 0;
        }
        gl.deleteSync(fence.sync);
        record.shutdown = null;
        return status === 0x911A || status === 0x911C ? 1 : 0; // ALREADY_SIGNALED or CONDITION_SATISFIED
    } catch (e) {
        if (record.shutdown) {
            record.shutdown.failed = true;
        }
        return 0;
    }
});

EM_JS(void, NovaGraphicsReleaseCanvas, (const void* owner), {
    const claims = Module['novaCanvasClaims'];
    const record = claims.get(owner);
    const fence = record.shutdown;
    if (fence && !record.lost && !fence.gl.isContextLost()) {
        fence.gl.deleteSync(fence.sync);
    }
    record.canvas.removeEventListener('webglcontextlost', record.onLoss);
    delete record.canvas[Symbol.for('nova.graphics.webgl2.owner')];
    claims.delete(owner);
});
// clang-format on

struct WebHost {
    explicit WebHost(AllocatorContext alloc) noexcept : allocator(alloc) {}

    ~WebHost() noexcept {
        device.Reset();
        if (claimed) {
            NovaGraphicsReleaseCanvas(this);
        }
    }

    AllocatorContext allocator;
    Unique<Device> device{};
    Context context = 0;
    rhi::webgl2::WebGL2DefaultFramebuffer framebuffer{};
    rhi::SubmissionToken before{};
    bool claimed = false;
    bool acquired = false;
    bool lost = false;
    bool shutdownReady = false;
};

Status Failure(const Error& error) noexcept {
    switch (error.code) {
        case ErrorCode::UnsupportedPlatform:
            return Status::Unsupported;
        case ErrorCode::OutOfCapacity:
        case ErrorCode::OutOfMemory:
            return Status::Capacity;
        case ErrorCode::DeviceLost:
        case ErrorCode::SurfaceLost:
            return Status::Unavailable;
        case ErrorCode::InvalidHandle:
            return Status::Stale;
        case ErrorCode::InvalidArgument:
            return Status::Invalid;
        default:
            return Status::Failed;
    }
}

bool Bind(const WebHost& host) noexcept {
    return emscripten_webgl_get_current_context() == host.context ||
           emscripten_webgl_make_context_current(host.context) == EMSCRIPTEN_RESULT_SUCCESS;
}

bool PollShutdown(Backend& backend) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (!host || host->device.Get() != backend.gpu) {
        return false;
    }
    if (host->lost || host->shutdownReady) {
        return true;
    }
    const Context previous = emscripten_webgl_get_current_context();
    if (!Bind(*host)) {
        return NovaGraphicsCanvasLost(host) != 0;
    }
    host->shutdownReady = NovaGraphicsPollShutdown(host, host->context) != 0;
    if (previous != host->context) {
        (void)emscripten_webgl_make_context_current(previous);
    }
    return host->shutdownReady;
}

bool Lost(WebHost& host) noexcept {
    // An RHI error by itself does not prove that the GPU has stopped using
    // this generation. Only the owned context or its trusted DOM event can.
    if (host.lost) {
        return true;
    }
    if (emscripten_is_webgl_context_lost(host.context)) {
        // Poll marks the lost generation without a blocking fence wait. A
        // previous sync fault may suppress Poll but cannot undo physical loss.
        host.lost = true;
        host.device->Poll();
    } else {
        host.lost = NovaGraphicsCanvasLost(&host) != 0;
    }
    return host.lost;
}

bool Ready(WebHost& host) noexcept {
    if (!Bind(host) || Lost(host) || host.device->IsLost()) {
        return false;
    }
    const auto& info = host.device->GetContextInfo();
    return info.drawingBufferWidth == host.framebuffer.width && info.drawingBufferHeight == host.framebuffer.height;
}

bool OwnsImage(const WebHost& host, const rhi::SwapchainImage& image) noexcept {
    return host.acquired && rhi::IsValidSwapchainImage(image, host.device->GetEpoch()) && image.imageIndex == 0 &&
           image.texture == host.framebuffer.colorTexture && image.view == host.framebuffer.colorView;
}

Status CreateDevice(WebHost& host, const Surface& target) noexcept {
    rhi::webgl2::WebGL2DeviceDesc desc{};
    desc.canvasSelector = StringView(target.canvas);
    desc.width = target.width;
    desc.height = target.height;
    desc.alpha = true;
    desc.depth = false;
#if defined(NOVA_GRAPHICS_TESTS)
    desc.enableValidation = true;
#endif
    auto opened = Device::Create(host.allocator, desc);
    if (opened.IsErr()) {
        return Failure(opened.GetError());
    }
    host.device = std::move(opened.Value());
    host.context = emscripten_webgl_get_current_context();
    if (!host.context || Lost(host)) {
        return Status::Unavailable;
    }
    const auto targetBuffer = host.device->AcquireDefaultFramebuffer();
    if (targetBuffer.IsErr()) {
        return Failure(targetBuffer.GetError());
    }
    host.framebuffer = targetBuffer.Value();
    if (host.framebuffer.width != target.width || host.framebuffer.height != target.height) {
        return Status::Unavailable;
    }
    return Status::Ok;
}

} // namespace

Status OpenBackend(Backend& backend, AllocatorContext allocator, const Surface& target) noexcept {
    if (backend.host || backend.gpu || backend.chain) {
        return Status::Conflict;
    }
    if (target.window) {
        return Status::Unsupported;
    }
    if (!allocator.IsValid() || !target.canvas || !target.canvas[0] || !target.width || !target.height ||
        StringView(target.canvas).Size() >= 128) {
        return Status::Invalid;
    }
    auto host = MakeUnique<WebHost>(allocator, allocator);
    if (!host) {
        return Status::Capacity;
    }
    const int claim = NovaGraphicsClaimCanvas(target.canvas, host.Get());
    if (claim != 1) {
        if (claim == -2) {
            return Status::Conflict;
        }
        return claim == -1 ? Status::Invalid : Status::Unsupported;
    }
    host->claimed = true;
    const Context previous = emscripten_webgl_get_current_context();
    const Status status = CreateDevice(*host, target);
    if (status != Status::Ok) {
        host.Reset();
        (void)emscripten_webgl_make_context_current(previous);
        return status;
    }
    backend.gpu = host->device.Get();
    backend.host = host.Release();
    backend.pollShutdown = PollShutdown;
    backend.adapterVendor = 0;
    backend.adapterDevice = 0;
    return Status::Ok;
}

void CloseBackend(Backend& backend) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (host) {
        const Context previous = emscripten_webgl_get_current_context();
        const Context restore = previous == host->context ? 0 : previous;
        if (Bind(*host) && !Lost(*host)) {
            (void)host->device->ReleaseDefaultFramebuffer();
        }
        const AllocatorContext allocator = host->allocator;
        host->~WebHost();
        (void)allocator.DeallocateRaw(host, sizeof(WebHost), alignof(WebHost));
        (void)emscripten_webgl_make_context_current(restore);
    }
    backend = {};
}

Status ResizeTarget(Backend& backend, const Surface& target) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (!host || !Bind(*host) || Lost(*host) || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!NovaGraphicsOwnsCanvas(host, target.canvas)) {
        return Status::Stale;
    }
    const auto& info = host->device->GetContextInfo();
    if (info.drawingBufferWidth != target.width || info.drawingBufferHeight != target.height) {
        return Status::Unavailable;
    }
    // Refresh the descriptors of framebuffer zero without spinning on a
    // fence or replacing the WebGL context.
    host->acquired = false;
    host->before = {};
    const auto refreshed = host->device->AcquireDefaultFramebuffer();
    if (refreshed.IsErr()) {
        return Failure(refreshed.GetError());
    }
    const auto& buffer = refreshed.Value();
    if (buffer.width != target.width || buffer.height != target.height) {
        host->framebuffer = {};
        return Status::Unavailable;
    }
    host->framebuffer = buffer;
    return Status::Ok;
}

Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (!host || !Ready(*host)) {
        return Status::Unavailable;
    }
    // Framebuffer zero belongs to the device. A failed encoder can retry
    // without releasing a borrowed image or allocating another swapchain.
    const auto& fb = host->framebuffer;
    image = {fb.colorTexture, fb.colorView, 0, host->device->GetEpoch(), true};
    host->before = host->device->LastSubmittedToken();
    host->acquired = true;
    return Status::Ok;
}

Status PresentTarget(Backend& backend, const rhi::SwapchainImage& image, rhi::SubmissionToken token) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (!host || !Ready(*host)) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image) || !token.MatchesEpoch(image.epoch) || token == host->before ||
        token != host->device->LastSubmittedToken()) {
        return Status::Stale;
    }
    // The browser composites the default framebuffer after control returns
    // to its event loop. This acknowledges submission, not GPU completion.
    host->acquired = false;
    return Status::Ok;
}

Status ReadPixels(Backend& backend, const rhi::SwapchainImage& image, Pixels pixels) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (!host || !Ready(*host)) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image)) {
        return Status::Stale;
    }
    if (!pixels.rgba) {
        return pixels.bytes ? Status::Invalid : Status::Unavailable;
    }
    const uint64_t count = uint64_t(host->framebuffer.width) * host->framebuffer.height;
    if (count > SIZE_MAX / 4 || pixels.bytes < count * 4) {
        return Status::Capacity;
    }
    const auto read = host->device->ReadDefaultFramebufferRGBA8TopLeft({pixels.rgba, static_cast<size_t>(count * 4)});
    return read.IsOk() ? Status::Ok : Failure(read.GetError());
}

bool ConfirmLost(Backend& backend) noexcept {
    auto* host = static_cast<WebHost*>(backend.host);
    if (!host) {
        return false;
    }
    (void)Bind(*host);
    return Lost(*host);
}

} // namespace nova::graphics::detail
