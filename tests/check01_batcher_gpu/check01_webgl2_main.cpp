#include "check01_scene.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::check01_batcher_gpu;

Unique<WebGL2Device> gDevice;
OldEpochSnapshot gOldSnap;
u32 gInitialEpoch = 0u;
u32 gInitialGeneration = 0u;
u64 gInitialImageHash = 0u;

u64 HashRgbaImage(const uint8_t* bytes, size_t size) noexcept {
    u64 h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0u; i < size; ++i) {
        h ^= static_cast<u64>(bytes[i]);
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

bool CheckImageNonBlankAndClearBg(const uint8_t* rgba) noexcept {
    // Pixel (4, 4) must match the configured clear color (20, 28, 41, 255).
    const size_t bgIdx = (static_cast<size_t>(4u) * kWidth + 4u) * 4u;
    if (rgba[bgIdx + 0u] != 20u || rgba[bgIdx + 1u] != 28u || rgba[bgIdx + 2u] != 41u || rgba[bgIdx + 3u] != 255u) {
        printf("error context=image_bg_probe r=%u g=%u b=%u a=%u\n", rgba[bgIdx + 0u], rgba[bgIdx + 1u],
               rgba[bgIdx + 2u], rgba[bgIdx + 3u]);
        return false;
    }
    uint32_t nonBgPixels = 0u;
    for (size_t off = 0u; off < kImageBytes; off += 4u) {
        if (rgba[off + 0u] != 20u || rgba[off + 1u] != 28u || rgba[off + 2u] != 41u || rgba[off + 3u] != 255u) {
            ++nonBgPixels;
        }
    }
    if (nonBgPixels < 2048u) {
        printf("error context=image_non_bg_coverage pixels=%u\n", nonBgPixels);
        return false;
    }
    return true;
}

bool VerifyDeviceLostRejection(WebGL2Device& gl) noexcept {
    if (!gl.IsLost() || !gl.IsContextLost()) {
        printf("error context=lost_state_check isLost=%u isCtxLost=%u\n", gl.IsLost() ? 1u : 0u,
               gl.IsContextLost() ? 1u : 0u);
        return false;
    }
    // Creating a resource while the device is lost must fail cleanly with DeviceLost
    // without mutating live handle counts or emitting WebGL draws.
    BufferDesc bd{};
    bd.label = StringView("Check01.LostProbe");
    bd.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    bd.memory = MemoryType::CPUToGPU;
    bd.size = 64u;
    const Result<BufferHandle> probe = gl.CreateBuffer(bd);
    if (probe.IsOk() || probe.Code() != ErrorCode::DeviceLost) {
        printf("error context=lost_create_probe ok=%u code=%u\n", probe.IsOk() ? 1u : 0u,
               probe.IsErr() ? static_cast<unsigned>(probe.Code()) : 0u);
        return false;
    }
    return gl.LiveBufferCount() == 0u && gl.PendingDeferredCount() == 0u;
}

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

bool CaptureSession(bool recovery) {
    WebGL2Device& gl = *gDevice.Get();
    const u32 slot = recovery ? 1u : 0u;
    const u64 drawsBefore = gl.GetSyncStats().nativeDrawCalls;
    const bool ok = CheckResult(RenderCheck01Session(gl, gHeap.Context(), slot, recovery, gOldSnap, WebGL2Readback),
                                recovery ? "restored" : "initial") &&
                    CheckDeviceClean(gl);
    if (!ok) {
        const StringView text = gl.LastDiagnostic();
        printf("GL diagnostic %.*s\n", static_cast<int>(text.Size()), text.Data());
    }
    const u32 err = gl.PollGlError();
    const WebGL2ContextInfo& info = gl.GetContextInfo();
    const WebGL2ProgramStats prog = gl.GetProgramStats();
    const WebGL2SyncStats sync = gl.GetSyncStats();
    const u64 drawsDelta = sync.nativeDrawCalls >= drawsBefore ? (sync.nativeDrawCalls - drawsBefore) : 0u;
    const u64 imgHash = HashRgbaImage(gImages[slot], kImageBytes);
    const bool hwOk = info.isWebGL2 && !info.contextLost && !gl.IsContextLost() && !gl.IsLost() &&
                      info.drawingBufferWidth == kWidth && info.drawingBufferHeight == kHeight &&
                      info.maxTextureSize >= static_cast<i32>(kWidth) && info.maxTextureImageUnits >= 2 &&
                      info.maxVertexAttribs >= 5 && prog.livePrograms == 0u && prog.programsLinked >= 2u &&
                      prog.programsDeleted >= prog.programsLinked && !sync.syncFaulted && sync.inFlightBatches == 0u &&
                      sync.fencesCreated == sync.fencesDeleted && drawsDelta == kExpectedBatches * 2u &&
                      gl.GetUploadRing().UsedBytes() == 0u && CheckImageNonBlankAndClearBg(gImages[slot]);
    if (!hwOk) {
        printf("error context=webgl2_hw_telemetry phase=%s drawsDelta=%llu liveProgs=%llu linked=%llu "
               "deleted=%llu fencesC=%llu fencesD=%llu inFlight=%llu ringUsed=%llu\n",
               recovery ? "restored" : "initial", static_cast<unsigned long long>(drawsDelta),
               static_cast<unsigned long long>(prog.livePrograms),
               static_cast<unsigned long long>(prog.programsLinked),
               static_cast<unsigned long long>(prog.programsDeleted),
               static_cast<unsigned long long>(sync.fencesCreated),
               static_cast<unsigned long long>(sync.fencesDeleted),
               static_cast<unsigned long long>(sync.inFlightBatches),
               static_cast<unsigned long long>(gl.GetUploadRing().UsedBytes()));
    } else {
        printf("check01_webgl2_telemetry phase=%s drawsDelta=%llu liveProgs=%llu fences=%llu imageHash=%016" PRIx64 "\n",
               recovery ? "restored" : "initial", static_cast<unsigned long long>(drawsDelta),
               static_cast<unsigned long long>(prog.livePrograms),
               static_cast<unsigned long long>(sync.fencesCreated), imgHash);
    }
    printf("glErrors=%u epoch=%u generation=%u\n", err, static_cast<unsigned>(gl.GetEpoch()), info.contextGeneration);
    if (!recovery && hwOk) {
        gInitialImageHash = imgHash;
    }
    return ok && hwOk && err == 0u;
}

} // namespace

extern "C" int check01_start() {
    // Guard against re-entrant start calls leaving stale state or pixels behind.
    if (gDevice.Get() != nullptr) {
        gOldSnap.Clear();
        gDevice.Reset();
    }
    memset(gImages, 0, sizeof(gImages));
    memset(gGraphImage, 0, sizeof(gGraphImage));
    gInitialEpoch = 0u;
    gInitialGeneration = 0u;
    gInitialImageHash = 0u;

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
    gInitialEpoch = gDevice->GetEpoch();
    gInitialGeneration = gDevice->GetContextInfo().contextGeneration;
    if (gInitialEpoch == 0u || gInitialGeneration < 1u || gDevice->IsLost() || gDevice->IsContextLost()) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 1;
    }
    if (!CaptureSession(false)) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 2;
    }
    if (!CheckResult(gDevice->TriggerContextLossForTest(), "TriggerContextLoss")) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 3;
    }
    if (!VerifyDeviceLostRejection(*gDevice)) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 3;
    }
    return 0;
}

extern "C" int check01_restore() {
    if (!gDevice.Get() || !gOldSnap.valid || !gDevice->IsLost() || !gDevice->IsContextLost()) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 1;
    }
    // Exercise retryable context restore failure (TD-018 / REC-13):
    // first restore attempt fails with InternalError, leaving device lost and retryable.
    const u32 genBeforeRetry = gDevice->GetContextInfo().contextGeneration;
    gDevice->SimulateNextRestoreFailureForTest();
    const Result<void> injectedFail = gDevice->FinishContextRestoreForTest();
    if (injectedFail.IsOk() || injectedFail.Code() != ErrorCode::InternalError || !gDevice->IsLost() ||
        !gDevice->IsContextLost() || gDevice->GetContextInfo().contextGeneration != genBeforeRetry ||
        !VerifyDeviceLostRejection(*gDevice)) {
        printf("error context=restore_retry_guard ok=%u code=%u lost=%u gen=%u\n", injectedFail.IsOk() ? 1u : 0u,
               injectedFail.IsErr() ? static_cast<unsigned>(injectedFail.Code()) : 0u,
               gDevice->IsLost() ? 1u : 0u, gDevice->GetContextInfo().contextGeneration);
        gOldSnap.Clear();
        gDevice.Reset();
        return 1;
    }

    if (!CheckResult(gDevice->FinishContextRestoreForTest(), "FinishContextRestore")) {
        gOldSnap.Clear();
        gDevice.Reset();
        return 1;
    }
    const bool stateOk = !gDevice->IsLost() && !gDevice->IsContextLost() &&
                         gDevice->GetEpoch() > gOldSnap.oldEpoch && gDevice->GetEpoch() > gInitialEpoch &&
                         gDevice->GetContextInfo().contextGeneration > gInitialGeneration;
    const bool sessionOk = stateOk && CaptureSession(true);
    const u64 restoredHash = HashRgbaImage(gImages[1], kImageBytes);
    const bool parityOk = sessionOk && memcmp(gImages[0], gImages[1], kImageBytes) == 0 &&
                          restoredHash == gInitialImageHash && gInitialImageHash != 0u;
    gOldSnap.Clear();
    gDevice.Reset();
    return CheckHeapClean() && parityOk ? 0 : 2;
}

extern "C" const unsigned char* check01_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}
