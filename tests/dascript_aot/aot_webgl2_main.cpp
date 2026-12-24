#include "aot_gpu_runner.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::aot_test;

Result<void> ReadWebGL2Texture(WebGL2Device& gl, TextureHandle source, Span<u8> dst) noexcept {
    if (!source.IsValid() || dst.Data() == nullptr || dst.Size() != kFrameBytes) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, "AOT.WebGL2", "invalid readback source or destination buffer", 1u});
    }
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

} // namespace

extern "C" const unsigned char* aot_gl_frame_ptr(unsigned index) {
    return (index < kCaptureCount) ? g_capturedFrames[index] : nullptr;
}

extern "C" unsigned aot_gl_frame_bytes() {
    return kFrameBytes;
}

extern "C" int aot_gl_run() {
    const BridgeInfo info = QueryScriptBridgeInfo();
    if (g_heap.ActiveCount() != 0u || g_heap.ActiveBytes() != 0u ||
        g_heap.InvalidDeallocationCount() != 0u || g_heap.CrossContextDeallocationCount() != 0u) {
        fprintf(stderr, "ERROR aot_gl_run: dirty allocator before start\n");
        return 1;
    }
    if (aot_gl_frame_bytes() != kFrameBytes ||
        aot_gl_frame_ptr(0u) != g_capturedFrames[0] ||
        aot_gl_frame_ptr(kCaptureCount) != nullptr ||
        aot_gl_frame_ptr(UINT32_MAX) != nullptr) {
        fprintf(stderr, "ERROR aot_gl_run: exported frame buffer contract mismatch\n");
        return 1;
    }

    bool ok = false;
    {
        WebGL2DeviceDesc desc{};
        desc.width = kFrameWidth;
        desc.height = kFrameHeight;
        desc.highPerformance = true;
        desc.failIfMajorPerformanceCaveat = true;
        auto created = WebGL2Device::Create(g_heap.Context(), desc);
        if (!CheckResult(created, "WebGL2Device.Create")) {
            return 1;
        }
        Unique<WebGL2Device> device = static_cast<Unique<WebGL2Device>&&>(created.Value());
        const u32 initGlErr = device->PollGlError();
        const bool initCtxOk = (initGlErr == 0u) &&
                               device->GetContextInfo().isWebGL2 &&
                               !device->IsContextLost() &&
                               (device->GetContextInfo().renderer[0] != '\0');
        if (!initCtxOk) {
            fprintf(stderr, "ERROR WebGL2 init state: glErr=%u isWebGL2=%d lost=%d renderer=%s\n",
                    initGlErr, device->GetContextInfo().isWebGL2 ? 1 : 0,
                    device->IsContextLost() ? 1 : 0, device->GetContextInfo().renderer);
        }
        ok = initCtxOk && RunEquivalenceSuite(*device.Get(), ReadWebGL2Texture, "webgl2");
        const u32 glErr = device->PollGlError();
        printf("WEBGL2 glErrors=%u isWebGL2=%d lost=%d\n",
               glErr, device->GetContextInfo().isWebGL2 ? 1 : 0, device->IsContextLost() ? 1 : 0);
        ok = ok && (glErr == 0u) && device->GetContextInfo().isWebGL2 && !device->IsContextLost() &&
             (device->PendingDeferredCount() == 0u);
    }
    const bool heapClean = HeapIsClean();
    if (!ok || !heapClean) {
        return 2;
    }
    printf("RESULT PASS mode=%s backend=webgl2\n", info.modeName);
    return 0;
}
