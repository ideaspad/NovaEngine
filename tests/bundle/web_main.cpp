#include "bundle_host.hpp"
#include "bundle_package.hpp"

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include "webgl2_device.hpp"

#include <stdio.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::bundle_test;

struct WebRuntime {
    AllocatorContext allocator;
    VirtualFs* fs = nullptr;
    Unique<rhi::webgl2::WebGL2Device> device;
    Array<uint8_t> readback;
    uint8_t pixel[4] = {0, 0, 0, 0};

    explicit WebRuntime(AllocatorContext value) : allocator(value), readback(value) {}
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
    const rhi::ColorF color{static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                            static_cast<float>(b) / 255.0f, 1.0f};
    auto cleared = runtime->device->ClearDefaultFramebuffer(color, 1.0f);
    if (!cleared) {
        return cleared;
    }
    const rhi::webgl2::WebGL2ContextInfo& info = runtime->device->GetContextInfo();
    const size_t required = static_cast<size_t>(info.drawingBufferWidth) * info.drawingBufferHeight * 4u;
    if (required == 0) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("BundleHost"), StringView("empty web drawing buffer"), 0});
    }
    if (runtime->readback.Capacity() < required && !runtime->readback.Reserve(required)) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("BundleHost"), StringView("readback allocation"), 0});
    }
    auto read = runtime->device->ReadDefaultFramebufferRGBA8TopLeft(
        Span<uint8_t>(runtime->readback.Data(), required));
    if (!read) {
        return read;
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
    if (!created) {
        printf("HOST web device error code=%s message=%.*s\n", ErrorCodeText(created.Code()),
               static_cast<int>(diagnostic.View().Size()), diagnostic.View().Data());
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
    if (g_runtime == nullptr || g_runtime->fs == nullptr) {
        return static_cast<int>(ErrorCode::InvalidState);
    }
    if (bundleLength <= 0 || pathLength <= 0 || dataLength < 0 ||
        static_cast<size_t>(bundleLength) + static_cast<size_t>(pathLength) + static_cast<size_t>(dataLength) >
            sizeof(g_stage)) {
        return static_cast<int>(ErrorCode::InvalidArgument);
    }
    const StringView bundle(g_stage, static_cast<size_t>(bundleLength));
    const StringView path(g_stage + bundleLength, static_cast<size_t>(pathLength));
    const Span<const uint8_t> data(reinterpret_cast<const uint8_t*>(g_stage + bundleLength + pathLength),
                                   static_cast<size_t>(dataLength));
    auto registered = g_runtime->fs->RegisterFile(bundle, path, data);
    return registered.IsOk() ? 0 : static_cast<int>(registered.Code());
}

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_run() {
    if (g_runtime == nullptr) {
        return -1;
    }
    RenderAdapter renderer{};
    renderer.device = g_runtime->device.Get();
    renderer.context = g_runtime;
    renderer.clear = &WebClear;
    HeapAllocator runHeap;
    HostResult result = RunCrossScenario(runHeap.Context(), *g_runtime->fs, renderer);
    uint64_t blocks = runHeap.ActiveCount();
    uint64_t bytes = runHeap.ActiveBytes();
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
    blocks += g_ioHeap != nullptr ? g_ioHeap->ActiveCount() : 0;
    bytes += g_ioHeap != nullptr ? g_ioHeap->ActiveBytes() : 0;
    delete g_runtime;
    g_runtime = nullptr;
    delete g_ioHeap;
    g_ioHeap = nullptr;
    PrintHostSummary(result, blocks, bytes);
    g_runResult = (result.ok && blocks == 0 && bytes == 0) ? 0 : 1;
    return g_runResult;
}

EMSCRIPTEN_KEEPALIVE int nova_bundle_host_checks() { return static_cast<int>(g_checks); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_failures() { return static_cast<int>(g_failures); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_render_frames() { return static_cast<int>(g_renderFrames); }
EMSCRIPTEN_KEEPALIVE int nova_bundle_host_render_bytes() { return static_cast<int>(g_renderBytes); }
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
