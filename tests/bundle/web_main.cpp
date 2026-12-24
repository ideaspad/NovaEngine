#include "bundle_host.hpp"
#include "bundle_package.hpp"

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include "webgl2_device.hpp"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::bundle_test;

[[nodiscard]] uint64_t SaturatingAddU64(uint64_t a, uint64_t b) noexcept {
    return (a > UINT64_MAX - b) ? UINT64_MAX : (a + b);
}

[[nodiscard]] int ClampU32ToInt(uint32_t value) noexcept {
    return (value > static_cast<uint32_t>(INT_MAX)) ? INT_MAX : static_cast<int>(value);
}

[[nodiscard]] int ClampU64ToInt(uint64_t value) noexcept {
    return (value > static_cast<uint64_t>(INT_MAX)) ? INT_MAX : static_cast<int>(value);
}

struct WebRuntime {
    AllocatorContext allocator;
    VirtualFs* fs = nullptr;
    Unique<rhi::webgl2::WebGL2Device> device;
    Array<uint8_t> readback;
    uint8_t pixel[4] = {0, 0, 0, 0};

    explicit WebRuntime(AllocatorContext value) noexcept : allocator(value), readback(value) {}
};

char g_stage[131072]{};
WebRuntime* g_runtime = nullptr;
HeapAllocator* g_ioHeap = nullptr;
uint32_t g_checks = 0;
uint32_t g_failures = 0;
uint64_t g_renderFrames = 0;
uint64_t g_renderBytes = 0;
uint8_t g_pixel[4] = {0, 0, 0, 0};
int g_runResult = -1;

void ReleaseRuntime() noexcept {
    if (g_runtime != nullptr) {
        g_runtime->readback.Reset();
        g_runtime->device.Reset();
        if (g_runtime->fs != nullptr) {
            g_runtime->fs->Clear();
            delete g_runtime->fs;
            g_runtime->fs = nullptr;
        }
        delete g_runtime;
        g_runtime = nullptr;
    }
    if (g_ioHeap != nullptr) {
        delete g_ioHeap;
        g_ioHeap = nullptr;
    }
}

Result<void> WebClear(void* context, uint8_t r, uint8_t g, uint8_t b) noexcept {
    auto* runtime = static_cast<WebRuntime*>(context);
    if (runtime == nullptr || !runtime->device) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("BundleHost"), StringView("web renderer unavailable"), 0});
    }
    if (runtime->device->IsContextLost()) {
        return Result<void>::Failure(
            Error{ErrorCode::DeviceLost, StringView("BundleHost"), StringView("webgl2 context lost"), 0});
    }
    const rhi::ColorF color{static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                            static_cast<float>(b) / 255.0f, 1.0f};
    auto cleared = runtime->device->ClearDefaultFramebuffer(color, 1.0f);
    if (!cleared) {
        return cleared;
    }
    if (runtime->device->PollGlError() != 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InternalError, StringView("BundleHost"), StringView("webgl2 error after clear"), 0});
    }
    const rhi::webgl2::WebGL2ContextInfo& info = runtime->device->GetContextInfo();
    const uint64_t width = static_cast<uint64_t>(info.drawingBufferWidth);
    const uint64_t height = static_cast<uint64_t>(info.drawingBufferHeight);
    if (width == 0u || height == 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("BundleHost"), StringView("empty web drawing buffer"), 0});
    }
    if (width > (static_cast<uint64_t>(SIZE_MAX) / 4u) / height) {
        return Result<void>::Failure(
            Error{ErrorCode::SizeOverflow, StringView("BundleHost"), StringView("web drawing buffer overflow"), 0});
    }
    const size_t required = static_cast<size_t>(width * height * 4u);
    if (required < 4u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("BundleHost"), StringView("undersized web drawing buffer"), 0});
    }
    if (runtime->readback.Capacity() < required && !runtime->readback.Reserve(required)) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("BundleHost"), StringView("readback allocation"), 0});
    }
    if (runtime->readback.Data() == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("BundleHost"), StringView("readback buffer null"), 0});
    }
    auto read = runtime->device->ReadDefaultFramebufferRGBA8TopLeft(
        Span<uint8_t>(runtime->readback.Data(), required));
    if (!read) {
        return read;
    }
    if (runtime->device->PollGlError() != 0u || runtime->device->IsContextLost()) {
        return Result<void>::Failure(
            Error{ErrorCode::InternalError, StringView("BundleHost"), StringView("webgl2 error after readback"), 0});
    }
    runtime->pixel[0] = runtime->readback.Data()[0];
    runtime->pixel[1] = runtime->readback.Data()[1];
    runtime->pixel[2] = runtime->readback.Data()[2];
    runtime->pixel[3] = runtime->readback.Data()[3];
    return Result<void>::Success();
}
} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_reset() {
    ReleaseRuntime();
    g_checks = g_failures = 0;
    g_renderFrames = g_renderBytes = 0;
    memset(g_pixel, 0, sizeof(g_pixel));
    g_runResult = -1;
    g_ioHeap = new HeapAllocator();
    if (g_ioHeap == nullptr) {
        return -1;
    }
    const AllocatorContext allocator = g_ioHeap->Context();
    if (!allocator.IsValid()) {
        ReleaseRuntime();
        return -1;
    }
    g_runtime = new WebRuntime(allocator);
    if (g_runtime == nullptr) {
        ReleaseRuntime();
        return -1;
    }
    g_runtime->fs = new VirtualFs(allocator);
    if (g_runtime->fs == nullptr) {
        ReleaseRuntime();
        return -1;
    }
    rhi::webgl2::WebGL2DeviceDesc desc{};
    desc.canvasSelector = StringView("#nova-canvas");
    desc.width = 320;
    desc.height = 192;
    desc.antialias = false;
    desc.alpha = false;
    desc.depth = true;
    desc.stencil = false;
    desc.preserveDrawingBuffer = true;
    String diagnostic(allocator);
    auto created = rhi::webgl2::WebGL2Device::Create(allocator, desc, &diagnostic);
    if (!created || !created.Value()) {
        const StringView diagView = diagnostic.View();
        const int diagLen =
            (diagView.Data() != nullptr)
                ? (diagView.Size() > static_cast<size_t>(INT_MAX) ? INT_MAX : static_cast<int>(diagView.Size()))
                : 0;
        const char* diagPtr = (diagView.Data() != nullptr) ? diagView.Data() : "";
        printf("HOST web device error code=%s message=%.*s\n",
               created ? "NULL" : ErrorCodeText(created.Code()), diagLen, diagPtr);
        fflush(stdout);
        ReleaseRuntime();
        return -1;
    }
    const rhi::u32 initGlError = created.Value()->PollGlError();
    if (initGlError != 0u || created.Value()->IsContextLost()) {
        printf("HOST web device post-init error gl_error=0x%x context_lost=%d\n",
               static_cast<unsigned>(initGlError), created.Value()->IsContextLost() ? 1 : 0);
        fflush(stdout);
        created.Value().Reset();
        ReleaseRuntime();
        return -1;
    }
    g_runtime->device = std::move(created.Value());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_stage_offset() {
    return static_cast<int>(reinterpret_cast<uintptr_t>(g_stage));
}
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_stage_capacity() {
    return static_cast<int>(sizeof(g_stage));
}

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_register_file(int bundleLength, int pathLength, int dataLength) {
    if (g_runtime == nullptr || g_runtime->fs == nullptr || !g_runtime->device) {
        return static_cast<int>(ErrorCode::InvalidState);
    }
    if (bundleLength <= 0 || pathLength <= 0 || dataLength < 0) {
        return static_cast<int>(ErrorCode::InvalidArgument);
    }
    const size_t bLen = static_cast<size_t>(bundleLength);
    const size_t pLen = static_cast<size_t>(pathLength);
    const size_t dLen = static_cast<size_t>(dataLength);
    if (bLen > sizeof(g_stage) || pLen > sizeof(g_stage) - bLen || dLen > sizeof(g_stage) - bLen - pLen) {
        return static_cast<int>(ErrorCode::InvalidArgument);
    }
    const StringView bundle(g_stage, bLen);
    const StringView path(g_stage + bLen, pLen);
    const Span<const uint8_t> data(reinterpret_cast<const uint8_t*>(g_stage + bLen + pLen), dLen);
    auto registered = g_runtime->fs->RegisterFile(bundle, path, data);
    return registered.IsOk() ? 0 : static_cast<int>(registered.Code());
}

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_run() {
    if (g_runtime == nullptr || g_runtime->fs == nullptr || !g_runtime->device || g_ioHeap == nullptr) {
        ReleaseRuntime();
        g_runResult = -1;
        return -1;
    }
    RenderAdapter renderer{};
    renderer.device = g_runtime->device.Get();
    renderer.context = g_runtime;
    renderer.clear = &WebClear;
    HeapAllocator runHeap;
    HostResult result = RunCrossScenario(runHeap.Context(), *g_runtime->fs, renderer);
    const rhi::u32 finalGlError = g_runtime->device->PollGlError();
    const bool contextLost = g_runtime->device->IsContextLost();
    if (finalGlError != 0u || contextLost) {
        printf("HOST web post-run gl_error=0x%x context_lost=%d\n",
               static_cast<unsigned>(finalGlError), contextLost ? 1 : 0);
        result.ok = false;
        if (result.failures != UINT32_MAX) {
            ++result.failures;
        }
    }
    uint64_t blocks = runHeap.ActiveCount();
    uint64_t bytes = runHeap.ActiveBytes();
    uint64_t allocErrors = SaturatingAddU64(runHeap.InvalidDeallocationCount(),
                                            runHeap.CrossContextDeallocationCount());
    g_checks = result.checks;
    g_failures = result.failures;
    g_renderFrames = result.renderFrames;
    g_renderBytes = result.renderBytes;
    memcpy(g_pixel, g_runtime->pixel, sizeof(g_pixel));
    g_runtime->readback.Reset();
    g_runtime->device.Reset();
    if (g_runtime->fs != nullptr) {
        g_runtime->fs->Clear();
        delete g_runtime->fs;
        g_runtime->fs = nullptr;
    }
    blocks = SaturatingAddU64(blocks, g_ioHeap->ActiveCount());
    bytes = SaturatingAddU64(bytes, g_ioHeap->ActiveBytes());
    allocErrors = SaturatingAddU64(allocErrors, g_ioHeap->InvalidDeallocationCount());
    allocErrors = SaturatingAddU64(allocErrors, g_ioHeap->CrossContextDeallocationCount());
    delete g_runtime;
    g_runtime = nullptr;
    delete g_ioHeap;
    g_ioHeap = nullptr;
    if (allocErrors != 0u) {
        printf("HOST web allocator_errors=%llu\n", static_cast<unsigned long long>(allocErrors));
        result.ok = false;
    }
    PrintHostSummary(result, blocks, bytes);
    fflush(stdout);
    g_runResult = (result.ok && blocks == 0u && bytes == 0u && allocErrors == 0u) ? 0 : 1;
    return g_runResult;
}

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_checks() { return ClampU32ToInt(g_checks); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_failures() { return ClampU32ToInt(g_failures); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_render_frames() { return ClampU64ToInt(g_renderFrames); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_render_bytes() { return ClampU64ToInt(g_renderBytes); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_pixel_r() { return g_pixel[0]; }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_pixel_g() { return g_pixel[1]; }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_pixel_b() { return g_pixel[2]; }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_pixel_a() { return g_pixel[3]; }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_run_result() { return g_runResult; }

} // extern "C"

int main() {
    return 0;
}

#endif
