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
u32 gGlZeroChecks = 0u;

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

bool WebGL2AssertGlClean(WebGL2Device& gl, const char* stage) noexcept {
    const u32 err = gl.PollGlError();
    const bool healthy = (err == 0u) && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
    if (!healthy) {
        const StringView text = gl.LastDiagnostic();
        printf("r10_gl_error stage=%s err=%u lost=%d diag=%.*s\n", stage, err, gl.IsContextLost() ? 1 : 0,
               static_cast<int>(text.Size()), text.Data());
        return false;
    }
    ++gGlZeroChecks;
    return true;
}

bool CaptureSession(bool recovery) {
    WebGL2Device& gl = *gDevice.Get();
    if (!WebGL2AssertGlClean(gl, recovery ? "pre_restore_session" : "pre_initial_session")) {
        return false;
    }
    const bool ok = RunGpuSuite(gl, WebGL2Readback, recovery, WebGL2AssertGlClean);
    if (!ok) {
        const StringView text = gl.LastDiagnostic();
        printf("GL diagnostic %.*s\n", static_cast<int>(text.Size()), text.Data());
    }
    const WebGL2ProgramStats prog = gl.GetProgramStats();
    const WebGL2SyncStats sync = gl.GetSyncStats();
    const WebGL2StateCacheStats cache = gl.GetStateCacheStats();
    const bool statsOk = (prog.livePrograms == 0u) && (prog.programsLinked > 0u) &&
                         (prog.programsDeleted == prog.programsLinked) &&
                         (sync.inFlightBatches == 0u) && !sync.syncFaulted && (sync.nativeDrawCalls > 0u) &&
                         (cache.programApplies > 0u) && (cache.scissorApplies > 0u) && (cache.viewportApplies > 0u);
    printf("r10_webgl2_stats recovery=%d glZeroChecks=%u liveProg=%llu linkedProg=%llu delProg=%llu "
           "nativeDraws=%llu inFlight=%llu syncFault=%d statsOk=%d\n",
           recovery ? 1 : 0, gGlZeroChecks, static_cast<unsigned long long>(prog.livePrograms),
           static_cast<unsigned long long>(prog.programsLinked),
           static_cast<unsigned long long>(prog.programsDeleted),
           static_cast<unsigned long long>(sync.nativeDrawCalls),
           static_cast<unsigned long long>(sync.inFlightBatches), sync.syncFaulted ? 1 : 0, statsOk ? 1 : 0);
    const u32 err = gl.PollGlError();
    printf("glErrors=%u epoch=%u generation=%u\n", err, static_cast<unsigned>(gl.GetEpoch()),
           gl.GetContextInfo().contextGeneration);
    if (err == 0u) {
        ++gGlZeroChecks;
    }
    return ok && statsOk && err == 0u && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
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
    if (buf.IsErr() || gDevice->GetBufferDesc(buf.Value()).IsErr() ||
        !WebGL2AssertGlClean(*gDevice.Get(), "post_sentinel_create")) {
        return 3;
    }
    gStaleBuffer = buf.Value();
    if (!CheckResult(gDevice->TriggerContextLossForTest(), "TriggerContextLoss") || !gDevice->IsLost() ||
        !gDevice->IsContextLost()) {
        return 4;
    }
    // Fail-closed check while context is lost: creating a new buffer must fail with DeviceLost.
    if (gDevice->CreateBuffer(sentinel).Code() != ErrorCode::DeviceLost) {
        printf("r10_lost_create_not_rejected\n");
        return 5;
    }
    return 0;
}

extern "C" int gpu_restore() {
    if (!gDevice.Get() || !CheckResult(gDevice->FinishContextRestoreForTest(), "FinishContextRestore")) {
        return 1;
    }
    const bool staleRejected = gDevice->GetBufferDesc(gStaleBuffer).Code() == ErrorCode::CrossContext &&
                               gDevice->DestroyBuffer(gStaleBuffer).Code() == ErrorCode::CrossContext;
    const bool postRestoreGlClean = WebGL2AssertGlClean(*gDevice.Get(), "post_restore_stale_check");
    const bool ok = !gDevice->IsLost() && !gDevice->IsContextLost() && gDevice->GetEpoch() > gOldEpoch &&
                    gDevice->GetContextInfo().contextGeneration > 1u && staleRejected && postRestoreGlClean &&
                    CaptureSession(true);
    const bool finalDeviceClean = CheckDeviceCleanTagged(*gDevice.Get(), "final_teardown");
    const bool finalGlClean = WebGL2AssertGlClean(*gDevice.Get(), "final_teardown");
    printf("r10_render2d_summary glZeroChecks=%u ok=%d\n", gGlZeroChecks,
           (ok && finalDeviceClean && finalGlClean) ? 1 : 0);
    gDevice.Reset();
    return CheckHeapClean() && ok && finalDeviceClean && finalGlClean ? 0 : 2;
}

extern "C" const unsigned char* gpu_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}
