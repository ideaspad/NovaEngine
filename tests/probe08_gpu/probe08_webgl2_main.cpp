#include "probe08_gpu_scene.hpp"
#include "webgl2_device.hpp"
#include <emscripten.h>

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::probe08_gpu;

char gReportStorage[4u * 1024u * 1024u]{};
uint32_t gReportLength = 0u;

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

uint64_t WebGL2ClockNs(void*) noexcept {
    const double ms = emscripten_get_now();
    return ms > 0.0 ? static_cast<uint64_t>(ms * 1000000.0) : 0u;
}

} // namespace

extern "C" int probe08_run() {
    gReportLength = 0u;
    bool ok = false;
    u32 glErr = 0u;
    bool isWebGL2 = false;
    bool isLost = true;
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
            const char* adapter = gl->GetContextInfo().renderer[0] ? gl->GetContextInfo().renderer : "WebGL2 Hardware";
            ok = RunProbe08GpuSuite(*gl.Get(), WebGL2Readback, probe::CaptureSource::GpuWebGL2, adapter, reportJson,
                                    &WebGL2ClockNs);
            glErr = gl->PollGlError();
            isWebGL2 = gl->GetContextInfo().isWebGL2;
            isLost = gl->IsContextLost();
            printf("glErrors=%u epoch=%u generation=%u renderer=%s\n",
                   glErr, static_cast<unsigned>(gl->GetEpoch()),
                   gl->GetContextInfo().contextGeneration, adapter);
        } else {
            (void)CheckResult(created.GetError(), "WebGL2Device::Create");
        }
        if (ok && reportJson.Size() < sizeof(gReportStorage)) {
            memcpy(gReportStorage, reportJson.Data(), reportJson.Size());
            gReportLength = static_cast<uint32_t>(reportJson.Size());
        } else {
            ok = false;
        }
    }
    const bool clean = CheckHeapClean();
    if (!ok || !clean || glErr != 0u || !isWebGL2 || isLost) {
        return 1;
    }
    printf("PASS PROBE08_WEBGL2\n");
    return 0;
}

extern "C" const char* probe08_report_ptr() {
    return gReportStorage;
}

extern "C" uint32_t probe08_report_len() {
    return gReportLength;
}
