#include "data03_gpu_scene.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::data03;

char gReportStorage[8u * 1024u * 1024u]{};
uint32_t gReportLength = 0u;

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) noexcept {
    if (!source.IsValid() || dst.Data() == nullptr || dst.Size() != kImageBytes) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, "DATA03.WebGL2", "invalid readback source or buffer size", 1u});
    }
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

} // namespace

extern "C" int data03_run() {
    gReportLength = 0u;
    gReportStorage[0] = '\0';
    memset(gFrames, 0, sizeof(gFrames));
    memset(gParityScratchFrame, 0, sizeof(gParityScratchFrame));

    if (gHeap.ActiveCount() != 0u || gHeap.ActiveBytes() != 0u ||
        gHeap.InvalidDeallocationCount() != 0u || gHeap.CrossContextDeallocationCount() != 0u) {
        printf("FAIL [DATA03:webgl2] dirty allocator before start\n");
        return 1;
    }

    bool ok = false;
    u32 glErr = 0u;
    bool isWebGL2 = false;
    bool isLost = true;
    uint64_t hostGlyphCalls = 0u;
    {
        String reportJson(gHeap.Context());
        WebGL2DeviceDesc desc;
        desc.width = kWidth;
        desc.height = kHeight;
        desc.highPerformance = true;
        desc.failIfMajorPerformanceCaveat = true;
        auto created = WebGL2Device::Create(gHeap.Context(), desc);
        if (created.IsOk()) {
            Unique<WebGL2Device> gl = static_cast<Unique<WebGL2Device>&&>(created.Value());
            const u32 initGlErr = gl->PollGlError();
            ui::WebCanvasGlyphRasterizer rasterizer(1.0f);
            const char* adapter = gl->GetContextInfo().renderer[0] ? gl->GetContextInfo().renderer : "WebGL2 Hardware";
            const bool initReady = (initGlErr == 0u) && gl->GetContextInfo().isWebGL2 && !gl->IsContextLost() &&
                                   (gl->GetContextInfo().renderer[0] != '\0') && rasterizer.IsHostAvailable();
            if (!initReady) {
                printf("FAIL [DATA03:webgl2] init check failed initGlErr=%u isWebGL2=%d lost=%d hostRaster=%d\n",
                       initGlErr, gl->GetContextInfo().isWebGL2 ? 1 : 0, gl->IsContextLost() ? 1 : 0,
                       rasterizer.IsHostAvailable() ? 1 : 0);
            }
            ok = initReady && RunData03GpuSuite(*gl.Get(), WebGL2Readback, &rasterizer, "webgl2", adapter, reportJson);
            glErr = gl->PollGlError();
            isWebGL2 = gl->GetContextInfo().isWebGL2;
            isLost = gl->IsContextLost();
            hostGlyphCalls = rasterizer.HostCallCount();
            ok = ok && (hostGlyphCalls > 0u) && (gl->PendingDeferredCount() == 0u);
            printf("glErrors=%u epoch=%u generation=%u hostGlyphCalls=%llu renderer=%s\n",
                   glErr, static_cast<unsigned>(gl->GetEpoch()),
                   gl->GetContextInfo().contextGeneration,
                   static_cast<unsigned long long>(hostGlyphCalls), adapter);
        } else {
            (void)CheckResult(created.GetError(), "WebGL2Device::Create");
        }
        if (ok && reportJson.Size() > 0u && reportJson.Size() < sizeof(gReportStorage)) {
            memcpy(gReportStorage, reportJson.Data(), reportJson.Size());
            gReportStorage[reportJson.Size()] = '\0';
            gReportLength = static_cast<uint32_t>(reportJson.Size());
        } else {
            gReportLength = 0u;
            gReportStorage[0] = '\0';
            ok = false;
        }
    }
    const bool clean = CheckHeapClean();
    if (!ok || !clean || glErr != 0u || !isWebGL2 || isLost) {
        return 1;
    }
    printf("PASS DATA03_WEBGL2\n");
    return 0;
}

extern "C" const char* data03_report_ptr() {
    return (gReportLength > 0u) ? gReportStorage : nullptr;
}

extern "C" uint32_t data03_report_len() {
    return gReportLength;
}
