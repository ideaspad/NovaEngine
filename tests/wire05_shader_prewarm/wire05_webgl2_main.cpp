#include <emscripten/emscripten.h>

#include "webgl2_device.hpp"
#include "wire05_scene.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::wire05_shader_prewarm;

double NowMicroseconds() noexcept {
    return emscripten_get_now() * 1000.0;
}

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) noexcept {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

bool RunWebGL2Session(bool coldSession) {
    WebGL2DeviceDesc desc;
    desc.canvasSelector = StringView(coldSession ? "#nova-webgl2-cold" : "#nova-webgl2-warm");
    desc.width = kWidth;
    desc.height = kHeight;
    desc.highPerformance = true;
    desc.failIfMajorPerformanceCaveat = true;
    desc.enableValidation = true;
    Result<Unique<WebGL2Device>> created = WebGL2Device::Create(gHeap.Context(), desc);
    if (created.IsErr()) {
        (void)CheckResult(created.GetError(), "WebGL2Device::Create");
        return false;
    }
    Unique<WebGL2Device> device = static_cast<Unique<WebGL2Device>&&>(created.Value());
    WebGL2Device& gl = *device.Get();
    const bool ok = CheckResult(coldSession
                                    ? RunColdFirstFramePhase(gl, gHeap.Context(), NowMicroseconds, WebGL2Readback)
                                    : RunWarmAndNegativePhases(gl, gHeap.Context(), NowMicroseconds, WebGL2Readback),
                                coldSession ? "cold_session" : "warm_and_neg_session") &&
                    CheckDeviceClean(gl, coldSession ? "cold_session" : "warm_and_neg_session");
    if (!ok) {
        const StringView text = gl.LastDiagnostic();
        printf("GL diagnostic %.*s\n", static_cast<int>(text.Size()), text.Data());
    }
    const u32 err = gl.PollGlError();
    printf("gl_diag session=%s glErrors=%u epoch=%u generation=%u\n", coldSession ? "cold" : "warm_neg", err,
           static_cast<unsigned>(gl.GetEpoch()), gl.GetContextInfo().contextGeneration);
    const bool glOk = ok && err == 0u && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
    device.Reset();
    return glOk;
}

} // namespace

extern "C" int wire05_run() {
    const bool okCold = RunWebGL2Session(true);
    const bool okWarmNeg = okCold && RunWebGL2Session(false);
    bool parity = okWarmNeg;
    for (uint32_t i = 1u; i < kCaptureCount && parity; ++i) {
        if (memcmp(gImages[0], gImages[i], kImageBytes) != 0) {
            printf("error context=webgl2_pixel_parity_mismatch capture=%u\n", i);
            parity = false;
        }
    }
    const bool heapOk = CheckHeapClean();
    return (okCold && okWarmNeg && parity && heapOk) ? 0 : 1;
}

extern "C" const unsigned char* wire05_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}
