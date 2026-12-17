#include "check01_scene.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::check01_batcher_gpu;

Unique<WebGL2Device> gDevice;
OldEpochSnapshot gOldSnap;

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

bool CaptureSession(bool recovery) {
    WebGL2Device& gl = *gDevice.Get();
    const bool ok = CheckResult(RenderCheck01Session(gl, gHeap.Context(), recovery ? 1u : 0u, recovery, gOldSnap,
                                                     WebGL2Readback),
                                recovery ? "restored" : "initial") &&
                    CheckDeviceClean(gl);
    if (!ok) {
        const StringView text = gl.LastDiagnostic();
        printf("GL diagnostic %.*s\n", static_cast<int>(text.Size()), text.Data());
    }
    const u32 err = gl.PollGlError();
    printf("glErrors=%u epoch=%u generation=%u\n", err, static_cast<unsigned>(gl.GetEpoch()),
           gl.GetContextInfo().contextGeneration);
    return ok && err == 0u && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
}

} // namespace

extern "C" int check01_start() {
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
    gDevice = static_cast<Unique<WebGL2Device>&&>(created.Value());
    if (!CaptureSession(false)) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 2;
    }
    return CheckResult(gDevice->TriggerContextLossForTest(), "TriggerContextLoss") && gDevice->IsLost() &&
                   gDevice->IsContextLost()
               ? 0
               : 3;
}

extern "C" int check01_restore() {
    if (!gDevice.Get() || !CheckResult(gDevice->FinishContextRestoreForTest(), "FinishContextRestore")) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 1;
    }
    const bool ok = !gDevice->IsLost() && gDevice->GetEpoch() != gOldSnap.oldEpoch &&
                    gDevice->GetContextInfo().contextGeneration > 1u && CaptureSession(true) &&
                    memcmp(gImages[0], gImages[1], kImageBytes) == 0;
    gOldSnap.Clear();
    gDevice.Reset();
    return CheckHeapClean() && ok ? 0 : 2;
}

extern "C" const unsigned char* check01_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}
