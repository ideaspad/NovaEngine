#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

#include "memory/allocator.hpp"
#include "parity_scenes.hpp"
#include "parity_shaders_generated.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::parity;

struct WebGL2BackendCtx {
    WebGL2Device* device = nullptr;
    uint32_t firstGlErr = 0u;
    uint32_t glErrorCount = 0u;
};

double WebGL2NowMs(void*) noexcept {
#ifdef __EMSCRIPTEN__
    return emscripten_get_now();
#else
    return 0.0;
#endif
}

uint32_t WebGL2CheckBackendErrors(void* userCtx) noexcept {
    auto* c = static_cast<WebGL2BackendCtx*>(userCtx);
    if (c == nullptr || c->device == nullptr) return 1u;
    const uint32_t err = c->device->PollGlError();
    if (err != 0u) {
        if (c->firstGlErr == 0u) c->firstGlErr = err;
        c->glErrorCount += 1u;
        return err;
    }
    if (c->device->IsContextLost() || c->device->GetSyncStats().syncFaulted) {
        c->glErrorCount += 1u;
        return 1u;
    }
    return 0u;
}

Result<void> WebGL2UploadTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t w, uint32_t h,
                                      Span<const uint8_t> rgba) noexcept {
    auto* c = static_cast<WebGL2BackendCtx*>(userCtx);
    if (c == nullptr || c->device == nullptr || w == 0u || h == 0u) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.WebGL2"), StringView("invalid upload args"), 0u};
    }
    const uint64_t rowBytes = static_cast<uint64_t>(w) * 4u;
    if (rowBytes > UINT32_MAX || rowBytes > UINT64_MAX / h || rgba.Size() != static_cast<size_t>(rowBytes * h)) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.WebGL2"), StringView("upload size mismatch"), 0u};
    }
    WebGL2TextureUpload up{};
    up.texture = tex;
    up.width = w;
    up.height = h;
    up.depth = 1u;
    up.bytesPerRow = static_cast<uint32_t>(rowBytes);
    up.rowsPerImage = h;
    return c->device->WriteTexturePixels(up, rgba);
}

Result<void> WebGL2ReadbackTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t w, uint32_t h,
                                        Span<uint8_t> outRgba) noexcept {
    auto* c = static_cast<WebGL2BackendCtx*>(userCtx);
    if (c == nullptr || c->device == nullptr || w == 0u || h == 0u) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.WebGL2"), StringView("invalid readback args"), 0u};
    }
    const uint64_t expected = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4u;
    if (outRgba.Size() != static_cast<size_t>(expected)) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.WebGL2"), StringView("readback size mismatch"), 0u};
    }
    return c->device->ReadTextureRGBA8TopLeft(tex, 0u, outRgba);
}

ParityBackendOps MakeWebGL2Ops(WebGL2BackendCtx& ctx) noexcept {
    ParityBackendOps ops{};
    ops.device = ctx.device;
    ops.userCtx = &ctx;
    ops.isWebGL2 = true;
    ops.meshVsSource = StringView(shaders::kMeshVsGlsl);
    ops.meshFsSource = StringView(shaders::kMeshFsGlsl);
    ops.matVsSource = StringView(shaders::kMatVsGlsl);
    ops.matFsSource = StringView(shaders::kMatFsGlsl);
    ops.uploadTextureRGBA8 = &WebGL2UploadTextureRGBA8;
    ops.readbackTextureRGBA8 = &WebGL2ReadbackTextureRGBA8;
    ops.nowMs = &WebGL2NowMs;
    ops.checkBackendErrors = &WebGL2CheckBackendErrors;
    return ops;
}

struct JsonBuf {
    char* data = nullptr;
    size_t cap = 0u;
    size_t len = 0u;
    bool overflowed = false;

    void AppendRaw(const char* s) noexcept {
        if (!s || overflowed) return;
        const size_t n = strlen(s);
        if (len + n + 1u > cap) {
            overflowed = true;
            return;
        }
        memcpy(data + len, s, n);
        len += n;
        data[len] = '\0';
    }

    void AppendChar(char ch) noexcept {
        if (overflowed) return;
        if (len + 2u > cap) {
            overflowed = true;
            return;
        }
        data[len++] = ch;
        data[len] = '\0';
    }

    void AppendEscaped(const char* s) noexcept {
        AppendChar('"');
        for (const char* p = s; p && *p && !overflowed; ++p) {
            const unsigned char ch = static_cast<unsigned char>(*p);
            switch (ch) {
                case '"': AppendRaw("\\\""); break;
                case '\\': AppendRaw("\\\\"); break;
                case '\b': AppendRaw("\\b"); break;
                case '\f': AppendRaw("\\f"); break;
                case '\n': AppendRaw("\\n"); break;
                case '\r': AppendRaw("\\r"); break;
                case '\t': AppendRaw("\\t"); break;
                default:
                    if (ch < 0x20u) {
                        char esc[8]{};
                        snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned int>(ch));
                        AppendRaw(esc);
                    } else {
                        AppendChar(static_cast<char>(ch));
                    }
                    break;
            }
        }
        AppendChar('"');
    }
};

struct WebGL2ParityState {
    HeapAllocator heap{};
    Array<ParitySceneCapture> captures;
    char reportJson[65536]{};
    bool ok = false;

    WebGL2ParityState() noexcept : captures(heap.Context()) {}
};

WebGL2ParityState* gState = nullptr;

} // namespace

extern "C" {

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_parity_run_all() {
    delete gState;
    gState = new WebGL2ParityState();
    WebGL2ParityState& st = *gState;
    const AllocatorContext alloc = st.heap.Context();

    WebGL2ContextInfo info1{};
    WebGL2ContextInfo info2{};
    uint32_t glErr1 = 0u;
    uint32_t glErr2 = 0u;
    uint32_t glErrCount1 = 0u;
    uint32_t glErrCount2 = 0u;
    size_t rhiLive1 = 0u;
    size_t rhiLive2 = 0u;
    size_t rhiPending1 = 0u;
    size_t rhiPending2 = 0u;
    uint64_t livePrograms1 = 0u;
    uint64_t livePrograms2 = 0u;
    uint64_t inFlight1 = 0u;
    uint64_t inFlight2 = 0u;
    bool syncFaulted1 = false;
    bool syncFaulted2 = false;
    bool contextLost1 = false;
    bool contextLost2 = false;
    bool primaryOk = false;
    bool recoveryOk = false;
    char failDiag[256]{};

    if (!st.captures.Reserve(16u)) {
        snprintf(failDiag, sizeof(failDiag), "captures.Reserve(16) failed");
    } else {
        // ---- Phase 1: Primary WebGL2 device on #parity-canvas-1 ----
        {
            WebGL2DeviceDesc desc{};
            desc.canvasSelector = StringView("#parity-canvas-1");
            desc.width = 256u;
            desc.height = 256u;
            desc.depth = true;
            desc.stencil = true;
            desc.enableValidation = true;
            desc.uploadRingBytes = 4u * 1024u * 1024u;
            String diag(alloc);
            auto devRes = WebGL2Device::Create(alloc, desc, &diag);
            if (devRes.IsErr()) {
                snprintf(failDiag, sizeof(failDiag), "WebGL2Device::Create(phase1) failed: %.*s",
                         static_cast<int>(diag.View().Size()), diag.View().Data());
            } else {
                Unique<WebGL2Device> dev = static_cast<Unique<WebGL2Device>&&>(devRes.Value());
                info1 = dev->GetContextInfo();
                WebGL2BackendCtx bctx{dev.Get(), 0u, 0u};
                ParityGpuContext gpu(alloc, MakeWebGL2Ops(bctx));
                if (gpu.Initialize() && WebGL2CheckBackendErrors(&bctx) == 0u) {
                    primaryOk = RunPrimaryParityScenes(gpu, alloc, st.captures);
                } else {
                    snprintf(failDiag, sizeof(failDiag), "ParityGpuContext::Initialize(phase1) failed (glErr=%u)",
                             bctx.firstGlErr);
                }
                gpu.Destroy();
                (void)dev->WaitIdle();
                dev->CollectGarbage();
                (void)WebGL2CheckBackendErrors(&bctx);
                glErr1 = bctx.firstGlErr;
                glErrCount1 = bctx.glErrorCount;
                rhiLive1 = CountDeviceBaseLiveResources(*dev);
                rhiPending1 = CountDeviceBasePendingDeferred(*dev);
                livePrograms1 = dev->GetProgramStats().livePrograms;
                const WebGL2SyncStats sync1 = dev->GetSyncStats();
                syncFaulted1 = sync1.syncFaulted;
                inFlight1 = sync1.inFlightBatches;
                contextLost1 = dev->IsContextLost();
            }
        }

        // ---- Phase 2: Full WebGL2 context/device recreate on #parity-canvas-2 (Recovery dimension!) ----
        if (primaryOk) {
            WebGL2DeviceDesc desc{};
            desc.canvasSelector = StringView("#parity-canvas-2");
            desc.width = 256u;
            desc.height = 256u;
            desc.depth = true;
            desc.stencil = true;
            desc.enableValidation = true;
            desc.uploadRingBytes = 4u * 1024u * 1024u;
            String diag(alloc);
            auto devRes = WebGL2Device::Create(alloc, desc, &diag);
            if (devRes.IsErr()) {
                snprintf(failDiag, sizeof(failDiag), "WebGL2Device::Create(phase2 recovery) failed: %.*s",
                         static_cast<int>(diag.View().Size()), diag.View().Data());
            } else {
                Unique<WebGL2Device> dev = static_cast<Unique<WebGL2Device>&&>(devRes.Value());
                info2 = dev->GetContextInfo();
                WebGL2BackendCtx bctx{dev.Get(), 0u, 0u};
                ParityGpuContext gpu(alloc, MakeWebGL2Ops(bctx));
                if (gpu.Initialize() && WebGL2CheckBackendErrors(&bctx) == 0u) {
                    recoveryOk = RunRecoveryParityScenes(gpu, alloc, st.captures);
                } else {
                    snprintf(failDiag, sizeof(failDiag), "ParityGpuContext::Initialize(phase2) failed (glErr=%u)",
                             bctx.firstGlErr);
                }
                gpu.Destroy();
                (void)dev->WaitIdle();
                dev->CollectGarbage();
                (void)WebGL2CheckBackendErrors(&bctx);
                glErr2 = bctx.firstGlErr;
                glErrCount2 = bctx.glErrorCount;
                rhiLive2 = CountDeviceBaseLiveResources(*dev);
                rhiPending2 = CountDeviceBasePendingDeferred(*dev);
                livePrograms2 = dev->GetProgramStats().livePrograms;
                const WebGL2SyncStats sync2 = dev->GetSyncStats();
                syncFaulted2 = sync2.syncFaulted;
                inFlight2 = sync2.inFlightBatches;
                contextLost2 = dev->IsContextLost();
            }
        }
    }

    bool allScenesGpuOk = true;
    for (size_t i = 0u; i < st.captures.Size(); ++i) {
        allScenesGpuOk = allScenesGpuOk && st.captures[i].gpuOk;
    }

    st.ok = primaryOk && recoveryOk && allScenesGpuOk && glErr1 == 0u && glErr2 == 0u && glErrCount1 == 0u &&
            glErrCount2 == 0u && rhiLive1 == 0u && rhiLive2 == 0u && rhiPending1 == 0u && rhiPending2 == 0u &&
            livePrograms1 == 0u && livePrograms2 == 0u && inFlight1 == 0u && inFlight2 == 0u &&
            !syncFaulted1 && !syncFaulted2 && !contextLost1 && !contextLost2;

    JsonBuf jb{st.reportJson, sizeof(st.reportJson), 0u, false};
    char tmp[768]{};
    jb.AppendRaw("{\n");
    jb.AppendRaw("  \"backend\": \"webgl2\",\n");
    jb.AppendRaw("  \"vendor\": "); jb.AppendEscaped(info1.vendor); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"renderer\": "); jb.AppendEscaped(info1.renderer); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"version\": "); jb.AppendEscaped(info1.version); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"recoveryRenderer\": "); jb.AppendEscaped(info2.renderer); jb.AppendRaw(",\n");
    snprintf(tmp, sizeof(tmp),
             "  \"glErrPhase1\": %u,\n  \"glErrPhase2\": %u,\n"
             "  \"glErrorCountPhase1\": %u,\n  \"glErrorCountPhase2\": %u,\n"
             "  \"rhiLiveResourcesPhase1\": %zu,\n  \"rhiLiveResourcesPhase2\": %zu,\n"
             "  \"rhiPendingDeferredPhase1\": %zu,\n  \"rhiPendingDeferredPhase2\": %zu,\n"
             "  \"liveProgramsPhase1\": %llu,\n  \"liveProgramsPhase2\": %llu,\n"
             "  \"inFlightBatchesPhase1\": %llu,\n  \"inFlightBatchesPhase2\": %llu,\n"
             "  \"syncFaultedPhase1\": %s,\n  \"syncFaultedPhase2\": %s,\n"
             "  \"contextLostPhase1\": %s,\n  \"contextLostPhase2\": %s,\n"
             "  \"primaryOk\": %s,\n  \"recoveryOk\": %s,\n",
             glErr1, glErr2, glErrCount1, glErrCount2, rhiLive1, rhiLive2, rhiPending1, rhiPending2,
             static_cast<unsigned long long>(livePrograms1), static_cast<unsigned long long>(livePrograms2),
             static_cast<unsigned long long>(inFlight1), static_cast<unsigned long long>(inFlight2),
             syncFaulted1 ? "true" : "false", syncFaulted2 ? "true" : "false",
             contextLost1 ? "true" : "false", contextLost2 ? "true" : "false",
             primaryOk ? "true" : "false", recoveryOk ? "true" : "false");
    jb.AppendRaw(tmp);
    jb.AppendRaw("  \"failDiag\": "); jb.AppendEscaped(failDiag); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"scenes\": [\n");
    for (size_t i = 0u; i < st.captures.Size(); ++i) {
        const ParitySceneCapture& c = st.captures[i];
        jb.AppendRaw("    {\n");
        jb.AppendRaw("      \"name\": "); jb.AppendEscaped(c.name); jb.AppendRaw(",\n");
        jb.AppendRaw("      \"category\": "); jb.AppendEscaped(c.category); jb.AppendRaw(",\n");
        jb.AppendRaw("      \"refSceneName\": "); jb.AppendEscaped(c.refSceneName); jb.AppendRaw(",\n");
        snprintf(tmp, sizeof(tmp),
                 "      \"width\": %u,\n      \"height\": %u,\n      \"renderMs\": %.4f,\n      \"readbackMs\": %.4f,\n"
                 "      \"gpuHash\": \"0x%016llx\",\n      \"refHash\": \"0x%016llx\",\n"
                 "      \"contractChecksOk\": %s,\n      \"gpuOk\": %s,\n      \"details\": ",
                 c.width, c.height, c.renderMs, c.readbackMs, static_cast<unsigned long long>(c.gpuHash),
                 static_cast<unsigned long long>(c.refHash), c.contractChecksOk ? "true" : "false",
                 c.gpuOk ? "true" : "false");
        jb.AppendRaw(tmp);
        jb.AppendEscaped(c.details);
        jb.AppendRaw("\n    }");
        if (i + 1u < st.captures.Size()) jb.AppendRaw(",");
        jb.AppendRaw("\n");
    }
    jb.AppendRaw("  ]\n}\n");
    if (jb.overflowed) {
        st.ok = false;
        snprintf(st.reportJson, sizeof(st.reportJson), "{\"backend\":\"webgl2\",\"error\":\"reportJson overflow\"}\n");
    }
    return st.ok ? 0 : 1;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_parity_get_scene_count() {
    return gState ? static_cast<int32_t>(gState->captures.Size()) : 0;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const char* nova_parity_get_scene_name(int32_t idx) {
    if (!gState || idx < 0 || static_cast<size_t>(idx) >= gState->captures.Size()) return "";
    return gState->captures[static_cast<size_t>(idx)].name;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_parity_get_scene_width(int32_t idx) {
    if (!gState || idx < 0 || static_cast<size_t>(idx) >= gState->captures.Size()) return 0;
    return static_cast<int32_t>(gState->captures[static_cast<size_t>(idx)].width);
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_parity_get_scene_height(int32_t idx) {
    if (!gState || idx < 0 || static_cast<size_t>(idx) >= gState->captures.Size()) return 0;
    return static_cast<int32_t>(gState->captures[static_cast<size_t>(idx)].height);
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const uint8_t* nova_parity_get_gpu_ptr(int32_t idx) {
    if (!gState || idx < 0 || static_cast<size_t>(idx) >= gState->captures.Size()) return nullptr;
    return gState->captures[static_cast<size_t>(idx)].gpuRgba.Data();
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const uint8_t* nova_parity_get_ref_ptr(int32_t idx) {
    if (!gState || idx < 0 || static_cast<size_t>(idx) >= gState->captures.Size()) return nullptr;
    return gState->captures[static_cast<size_t>(idx)].refRgba.Data();
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const char* nova_parity_get_report_json() {
    return gState ? gState->reportJson : "{}";
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_parity_shutdown() {
    if (!gState) return 0;
    gState->captures.Reset();
    const uint64_t activeCount = gState->heap.ActiveCount();
    const uint64_t activeBytes = gState->heap.ActiveBytes();
    const uint64_t invalidFree = gState->heap.InvalidDeallocationCount();
    const uint64_t crossFree = gState->heap.CrossContextDeallocationCount();
    delete gState;
    gState = nullptr;
    const uint64_t issues = activeCount + (activeBytes > 0u ? 1u : 0u) + invalidFree + crossFree;
    return issues > static_cast<uint64_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(issues);
}

} // extern "C"
