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
u32 gGlZeroChecks = 0u;

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

bool WebGL2AssertGlClean(WebGL2Device& gl, const char* stage) noexcept {
    const u32 err = gl.PollGlError();
    const bool healthy = (err == 0u) && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
    if (!healthy) {
        const StringView text = gl.LastDiagnostic();
        printf("r10_probe08_gl_error stage=%s err=%u lost=%d diag=%.*s\n", stage, err, gl.IsContextLost() ? 1 : 0,
               static_cast<int>(text.Size()), text.Data());
        return false;
    }
    ++gGlZeroChecks;
    return true;
}

uint64_t WebGL2ClockNs(void*) noexcept {
    const double ms = emscripten_get_now();
    return ms > 0.0 ? static_cast<uint64_t>(ms * 1000000.0) : 0u;
}

} // namespace

extern "C" int probe08_run() {
    gReportLength = 0u;
    gGlZeroChecks = 0u;
    bool ok = false;
    bool statsOk = false;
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
            const bool preClean = WebGL2AssertGlClean(*gl.Get(), "device_create");
            ok = preClean && RunProbe08GpuSuite(*gl.Get(), WebGL2Readback, probe::CaptureSource::GpuWebGL2, adapter,
                                                reportJson, &WebGL2ClockNs, &WebGL2AssertGlClean);
            const WebGL2ProgramStats prog = gl->GetProgramStats();
            const WebGL2SyncStats sync = gl->GetSyncStats();
            const WebGL2StateCacheStats cache = gl->GetStateCacheStats();
            statsOk = (prog.livePrograms == 0u) && (prog.programsLinked > 0u) &&
                      (prog.programsDeleted == prog.programsLinked) &&
                      (sync.inFlightBatches == 0u) && !sync.syncFaulted && (sync.nativeDrawCalls >= 7u) &&
                      (cache.programApplies > 0u) && (cache.viewportApplies > 0u) && (cache.scissorApplies > 0u);
            glErr = gl->PollGlError();
            if (glErr == 0u) {
                ++gGlZeroChecks;
            }
            isWebGL2 = gl->GetContextInfo().isWebGL2;
            isLost = gl->IsContextLost();
            printf("r10_probe08_webgl2 glZeroChecks=%u nativeDraws=%llu linkedProg=%llu delProg=%llu "
                   "liveProg=%llu inFlight=%llu syncFault=%d statsOk=%d\n",
                   gGlZeroChecks, static_cast<unsigned long long>(sync.nativeDrawCalls),
                   static_cast<unsigned long long>(prog.programsLinked),
                   static_cast<unsigned long long>(prog.programsDeleted),
                   static_cast<unsigned long long>(prog.livePrograms),
                   static_cast<unsigned long long>(sync.inFlightBatches), sync.syncFaulted ? 1 : 0, statsOk ? 1 : 0);
            printf("glErrors=%u epoch=%u generation=%u renderer=%s\n",
                   glErr, static_cast<unsigned>(gl->GetEpoch()),
                   gl->GetContextInfo().contextGeneration, adapter);
        } else {
            (void)CheckResult(created.GetError(), "WebGL2Device::Create");
        }
        if (ok && statsOk && reportJson.Size() < sizeof(gReportStorage)) {
            memcpy(gReportStorage, reportJson.Data(), reportJson.Size());
            gReportLength = static_cast<uint32_t>(reportJson.Size());
        } else {
            ok = false;
        }
    }
    const bool clean = CheckHeapClean();
    if (!ok || !statsOk || !clean || glErr != 0u || !isWebGL2 || isLost) {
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
