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
};

double WebGL2NowMs(void*) noexcept {
#ifdef __EMSCRIPTEN__
    return emscripten_get_now();
#else
    return 0.0;
#endif
}

Result<void> WebGL2UploadTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t w, uint32_t h,
                                      Span<const uint8_t> rgba) noexcept {
    auto* c = static_cast<WebGL2BackendCtx*>(userCtx);
    WebGL2TextureUpload up{};
    up.texture = tex;
    up.width = w;
    up.height = h;
    up.depth = 1u;
    up.bytesPerRow = w * 4u;
    up.rowsPerImage = h;
    return c->device->WriteTexturePixels(up, rgba);
}

Result<void> WebGL2ReadbackTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t, uint32_t,
                                        Span<uint8_t> outRgba) noexcept {
    auto* c = static_cast<WebGL2BackendCtx*>(userCtx);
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
    return ops;
}

struct JsonBuf {
    char* data = nullptr;
    size_t cap = 0u;
    size_t len = 0u;

    void AppendRaw(const char* s) noexcept {
        if (!s) return;
        const size_t n = strlen(s);
        if (len + n + 1u >= cap) return;
        memcpy(data + len, s, n);
        len += n;
        data[len] = '\0';
    }

    void AppendEscaped(const char* s) noexcept {
        AppendRaw("\"");
        for (const char* p = s; p && *p; ++p) {
            if (len + 3u >= cap) break;
            if (*p == '"' || *p == '\\') data[len++] = '\\';
            data[len++] = *p;
        }
        data[len] = '\0';
        AppendRaw("\"");
    }
};

struct WebGL2ParityState {
    HeapAllocator heap{};
    Array<ParitySceneCapture> captures;
    char reportJson[32768]{};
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
    (void)st.captures.Reserve(16u);

    WebGL2ContextInfo info1{};
    WebGL2ContextInfo info2{};
    uint32_t glErr1 = 0u;
    uint32_t glErr2 = 0u;
    bool primaryOk = false;
    bool recoveryOk = false;
    char failDiag[256]{};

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
            WebGL2BackendCtx bctx{dev.Get()};
            ParityGpuContext gpu(alloc, MakeWebGL2Ops(bctx));
            if (gpu.Initialize()) {
                primaryOk = RunPrimaryParityScenes(gpu, alloc, st.captures);
            } else {
                snprintf(failDiag, sizeof(failDiag), "ParityGpuContext::Initialize(phase1) failed");
            }
            gpu.Destroy();
            glErr1 = dev->PollGlError();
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
            WebGL2BackendCtx bctx{dev.Get()};
            ParityGpuContext gpu(alloc, MakeWebGL2Ops(bctx));
            if (gpu.Initialize()) {
                recoveryOk = RunRecoveryParityScenes(gpu, alloc, st.captures);
            } else {
                snprintf(failDiag, sizeof(failDiag), "ParityGpuContext::Initialize(phase2) failed");
            }
            gpu.Destroy();
            glErr2 = dev->PollGlError();
        }
    }

    st.ok = primaryOk && recoveryOk && glErr1 == 0u && glErr2 == 0u;

    JsonBuf jb{st.reportJson, sizeof(st.reportJson), 0u};
    char tmp[512]{};
    jb.AppendRaw("{\n");
    jb.AppendRaw("  \"backend\": \"webgl2\",\n");
    jb.AppendRaw("  \"vendor\": "); jb.AppendEscaped(info1.vendor); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"renderer\": "); jb.AppendEscaped(info1.renderer); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"version\": "); jb.AppendEscaped(info1.version); jb.AppendRaw(",\n");
    jb.AppendRaw("  \"recoveryRenderer\": "); jb.AppendEscaped(info2.renderer); jb.AppendRaw(",\n");
    snprintf(tmp, sizeof(tmp), "  \"glErrPhase1\": %u,\n  \"glErrPhase2\": %u,\n  \"primaryOk\": %s,\n  \"recoveryOk\": %s,\n",
             glErr1, glErr2, primaryOk ? "true" : "false", recoveryOk ? "true" : "false");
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
    const size_t leaks = gState->heap.ActiveCount();
    delete gState;
    gState = nullptr;
    return static_cast<int32_t>(leaks);
}

} // extern "C"
