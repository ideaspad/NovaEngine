#include <time.h>

#include "wire03_scene.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::wire03_rendergraph_2d;

rhi::u64 MonotonicNowNs(void*) noexcept {
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return static_cast<rhi::u64>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<rhi::u64>(ts.tv_nsec);
}

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

} // namespace

extern "C" int wire03_run() {
    bool ok = false;
    {
        WebGL2DeviceDesc desc;
        desc.width = kWidth;
        desc.height = kHeight;
        desc.highPerformance = true;
        desc.failIfMajorPerformanceCaveat = true;
        Result<Unique<WebGL2Device>> created = WebGL2Device::Create(gHeap.Context(), desc);
        if (created.IsErr()) {
            (void)CheckResult(created.GetError(), "WebGL2Device::Create");
            return 1;
        }
        WebGL2Device& gl = *created.Value().Get();
        ok = CheckResult(RenderWire03Session(gl, gHeap.Context(), WebGL2Readback, &MonotonicNowNs),
                         "RenderWire03Session") &&
             CheckDeviceClean(gl);
        if (!ok) {
            const StringView text = gl.LastDiagnostic();
            printf("GL diagnostic %.*s\n", static_cast<int>(text.Size()), text.Data());
        }
        const u32 err = gl.PollGlError();
        printf("glErrors=%u epoch=%u generation=%u\n", err, static_cast<unsigned>(gl.GetEpoch()),
               gl.GetContextInfo().contextGeneration);
        ok = ok && err == 0u && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
    }
    return CheckHeapClean() && ok ? 0 : 2;
}

extern "C" const unsigned char* wire03_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}
