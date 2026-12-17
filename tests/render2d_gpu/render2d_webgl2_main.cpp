#include "batch_audit.hpp"
#include "render2d_gpu_scene.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::render2d_gpu;

Unique<WebGL2Device> gDevice;
u32 gOldEpoch = 0u;
BufferHandle gStaleBuffer{};

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

bool CaptureSession(bool recovery) {
    WebGL2Device& gl = *gDevice.Get();
    const bool ok = RunGpuSuite(gl, WebGL2Readback, recovery);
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

extern "C" int gpu_start() {
    if (!RunSpecialABatchAudit(gHeap)) {
        return 10;
    }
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
        return 2;
    }
    gOldEpoch = gDevice->GetEpoch();
    BufferDesc sentinel;
    sentinel.usage = BufferUsage::Vertex;
    sentinel.size = 16u;
    Result<BufferHandle> buf = gDevice->CreateBuffer(sentinel);
    if (buf.IsErr()) {
        return 3;
    }
    gStaleBuffer = buf.Value();
    return CheckResult(gDevice->TriggerContextLossForTest(), "TriggerContextLoss") && gDevice->IsLost() &&
                   gDevice->IsContextLost()
               ? 0
               : 4;
}

extern "C" int gpu_restore() {
    if (!gDevice.Get() || !CheckResult(gDevice->FinishContextRestoreForTest(), "FinishContextRestore")) {
        return 1;
    }
    const bool ok = !gDevice->IsLost() && gDevice->GetEpoch() != gOldEpoch &&
                    gDevice->GetContextInfo().contextGeneration > 1u &&
                    gDevice->GetBufferDesc(gStaleBuffer).Code() == ErrorCode::CrossContext && CaptureSession(true);
    gDevice.Reset();
    return CheckHeapClean() && ok ? 0 : 2;
}

extern "C" const unsigned char* gpu_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}
