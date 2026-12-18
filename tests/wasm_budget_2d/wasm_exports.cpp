// Zero-STL Emscripten C-ABI bridge shared by Tier A (Standalone Nano AOT)
// and Tier B (C40-NoFusion-Oz .nvprog dynamic restore).

#include <emscripten/emscripten.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "budget_app.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/array.hpp"
#include "text/string.hpp"
#include "webgl2_device.hpp"

namespace nova::budget2d {
namespace {

HeapAllocator gEngineHeap;
HeapAllocator gScratchHeap;
Unique<rhi::webgl2::WebGL2Device> gDevice;
BudgetApp gApp;
bool gInitialized = false;
uint32_t gWidth = kDefaultWidth;
uint32_t gHeight = kDefaultHeight;
uint64_t gPointerSeq = 1u;
Array<uint8_t> gReadbackRgba;
char gLastError[512]{};
char gJsonBuf[24576]{};

void SetErr(const char* msg) noexcept {
    if (!msg) {
        gLastError[0] = '\0';
        return;
    }
    const size_t n = strlen(msg);
    const size_t m = n < (sizeof(gLastError) - 1u) ? n : (sizeof(gLastError) - 1u);
    memcpy(gLastError, msg, m);
    gLastError[m] = '\0';
}

void SetErrView(StringView sv) noexcept {
    if (!sv.Data() || sv.Size() == 0u) {
        gLastError[0] = '\0';
        return;
    }
    const size_t m = sv.Size() < (sizeof(gLastError) - 1u) ? sv.Size() : (sizeof(gLastError) - 1u);
    memcpy(gLastError, sv.Data(), m);
    gLastError[m] = '\0';
}

bool ResizeReadback(uint32_t w, uint32_t h) noexcept {
    const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    gReadbackRgba = Array<uint8_t>(gScratchHeap.Context());
    if (!gReadbackRgba.Reserve(bytes)) {
        return false;
    }
    for (size_t i = 0u; i < bytes; ++i) {
        if (!gReadbackRgba.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

class JsonWriter {
public:
    JsonWriter(char* buf, size_t cap) noexcept : m_buf(buf), m_cap(cap) {
        if (m_buf && m_cap > 0u) m_buf[0] = '\0';
    }
    void Raw(const char* s) noexcept {
        if (!s || m_pos + 1u >= m_cap) return;
        const size_t n = strlen(s);
        const size_t rem = m_cap - 1u - m_pos;
        const size_t m = n < rem ? n : rem;
        memcpy(m_buf + m_pos, s, m);
        m_pos += m;
        m_buf[m_pos] = '\0';
    }
    void Char(char c) noexcept {
        if (m_pos + 1u >= m_cap) return;
        m_buf[m_pos++] = c;
        m_buf[m_pos] = '\0';
    }
    void Str(const char* s) noexcept {
        Char('"');
        if (s) {
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
                const unsigned char c = *p;
                if (c == '"') Raw("\\\"");
                else if (c == '\\') Raw("\\\\");
                else if (c == '\n') Raw("\\n");
                else if (c == '\r') Raw("\\r");
                else if (c == '\t') Raw("\\t");
                else if (c < 0x20u) {
                    char esc[8]{};
                    snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                    Raw(esc);
                } else {
                    Char(static_cast<char>(c));
                }
            }
        }
        Char('"');
    }
    void Rect(const ui::UiRectI& r) noexcept {
        char tmp[96]{};
        snprintf(tmp, sizeof(tmp), "{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}",
                 r.x, r.y, r.width, r.height);
        Raw(tmp);
    }

    char* m_buf = nullptr;
    size_t m_cap = 0u;
    size_t m_pos = 0u;
};

void ShutdownInternal(uint64_t& outLive, uint64_t& outPending, bool& outClean) noexcept {
    outLive = 0u;
    outPending = 0u;
    outClean = true;
    gApp.Shutdown();
    if (gDevice) {
        outLive = static_cast<uint64_t>(
            gDevice->LiveBufferCount() + gDevice->LiveTextureCount() + gDevice->LiveTextureViewCount() +
            gDevice->LiveSamplerCount() + gDevice->LiveShaderCount() + gDevice->LiveBindGroupCount() +
            gDevice->LiveBindGroupLayoutCount() + gDevice->LivePipelineLayoutCount() +
            gDevice->LiveRenderPipelineCount() + gDevice->LiveFenceCount() + gDevice->LiveSwapchainCount());
        outPending = static_cast<uint64_t>(gDevice->PendingDeferredCount());
        outClean = (outLive == 0u && outPending == 0u);
        gDevice.Reset();
    }
    gReadbackRgba.Reset();
    gInitialized = false;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE int nova_b2d_init(const char* canvasSelector, int width, int height, float dpr) {
    SetErr("");
    if (gInitialized) {
        uint64_t l = 0u, p = 0u;
        bool c = false;
        ShutdownInternal(l, p, c);
    }
    if (!canvasSelector || width < 64 || height < 64) {
        SetErr("invalid init arguments");
        return 0;
    }
    gWidth = static_cast<uint32_t>(width);
    gHeight = static_cast<uint32_t>(height);
    gPointerSeq = 1u;

    rhi::webgl2::WebGL2DeviceDesc devDesc{};
    devDesc.canvasSelector = StringView(canvasSelector);
    devDesc.width = gWidth;
    devDesc.height = gHeight;
    devDesc.antialias = false;
    devDesc.alpha = false;
    devDesc.depth = false;
    devDesc.stencil = false;
    devDesc.preserveDrawingBuffer = true;

    String diag(gScratchHeap.Context());
    Result<Unique<rhi::webgl2::WebGL2Device>> devRes =
        rhi::webgl2::WebGL2Device::Create(gEngineHeap.Context(), devDesc, &diag);
    if (devRes.IsErr()) {
        SetErrView(!diag.View().IsEmpty() ? diag.View() : devRes.GetError().message);
        return 0;
    }
    gDevice = static_cast<Unique<rhi::webgl2::WebGL2Device>&&>(devRes.Value());

    BudgetAppConfig cfg{};
    cfg.allocator = gEngineHeap.Context();
    cfg.device = gDevice.Get();
    cfg.width = gWidth;
    cfg.height = gHeight;
    cfg.dpr = dpr > 0.25f ? dpr : 1.0f;

    Result<void> initRes = gApp.Initialize(cfg);
    if (initRes.IsErr()) {
        SetErrView(initRes.GetError().message);
        uint64_t l = 0u, p = 0u;
        bool c = false;
        ShutdownInternal(l, p, c);
        return 0;
    }
    if (!ResizeReadback(gWidth, gHeight)) {
        SetErr("readback alloc failed");
        uint64_t l = 0u, p = 0u;
        bool c = false;
        ShutdownInternal(l, p, c);
        return 0;
    }
    gInitialized = true;
    return 1;
}

EMSCRIPTEN_KEEPALIVE const char* nova_b2d_shutdown() {
    uint64_t live = 0u, pending = 0u;
    bool clean = true;
    ShutdownInternal(live, pending, clean);
    const uint64_t hc = static_cast<uint64_t>(gEngineHeap.ActiveCount());
    const uint64_t hb = static_cast<uint64_t>(gEngineHeap.ActiveBytes());
    const uint64_t hi = static_cast<uint64_t>(gEngineHeap.InvalidDeallocationCount());
    const bool ok = clean && hc == 0u && hb == 0u && hi == 0u;
    snprintf(gJsonBuf, sizeof(gJsonBuf),
             "{\"ok\":%s,\"deviceClean\":%s,\"liveResources\":%llu,\"pendingDeferred\":%llu,"
             "\"heap\":{\"activeCount\":%llu,\"activeBytes\":%llu,\"invalidDeallocations\":%llu}}",
             ok ? "true" : "false", clean ? "true" : "false",
             static_cast<unsigned long long>(live), static_cast<unsigned long long>(pending),
             static_cast<unsigned long long>(hc), static_cast<unsigned long long>(hb),
             static_cast<unsigned long long>(hi));
    return gJsonBuf;
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_load_nvprog(const uint8_t* bytes, uint32_t len) {
    if (!gInitialized) {
        SetErr("not initialized");
        return kScriptNotReady;
    }
    int32_t rc = kScriptOk;
    Result<void> r = gApp.LoadScriptPackageAndReset(bytes, len, &rc);
    if (r.IsErr()) {
        SetErrView(r.GetError().message);
        return rc != kScriptOk ? rc : kScriptDeserializeFail;
    }
    return kScriptOk;
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_step(int count, int moveDir, int moveY, int actionPressed) {
    if (!gInitialized || count <= 0 || count > 10000) return 0;
    for (int i = 0; i < count; ++i) {
        BudgetFrameInput in{};
        in.moveDir = moveDir;
        in.moveY = moveY;
        in.actionPressed = (actionPressed != 0);
        Result<void> r = gApp.StepFixed(in);
        if (r.IsErr()) {
            SetErrView(r.GetError().message);
            return 0;
        }
    }
    return 1;
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_click_button(int which, int times) {
    if (!gInitialized || times <= 0 || times > 16) return -1;
    const BudgetAppSnapshot s = gApp.Snapshot();
    const ui::UiRectI rect = (which == 0) ? s.boostBtnRect : (which == 1 ? s.restartBtnRect : ui::UiRectI{});
    if (rect.IsEmpty()) {
        SetErr("empty button rect");
        return -1;
    }
    const int32_t cx = rect.x + rect.width / 2;
    const int32_t cy = rect.y + rect.height / 2;
    int hits = 0;
    for (int i = 0; i < times; ++i) {
        Result<bool> r = gApp.ClickPointer(cx, cy, gPointerSeq++);
        if (r.IsErr()) {
            SetErrView(r.GetError().message);
            return -1;
        }
        if (r.Value()) ++hits;
    }
    return hits;
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_restart() {
    if (!gInitialized) return 0;
    Result<void> r = gApp.Restart();
    if (r.IsErr()) {
        SetErrView(r.GetError().message);
        return 0;
    }
    return 1;
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_trigger_panic() {
    if (!gInitialized) return kScriptNotReady;
    return gApp.TriggerScriptPanicCheck();
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_render() {
    if (!gInitialized) return 0;
    Result<void> r = gApp.Render();
    if (r.IsErr()) {
        SetErrView(r.GetError().message);
        return 0;
    }
    return 1;
}

EMSCRIPTEN_KEEPALIVE const uint8_t* nova_b2d_readback_rgba() {
    if (!gInitialized || !gDevice) return nullptr;
    const size_t expected = static_cast<size_t>(gWidth) * static_cast<size_t>(gHeight) * 4u;
    if (gReadbackRgba.Size() != expected) return nullptr;
    // Explicit on-demand GPU sync ONLY for requested offscreen readback
    // (matches Renderer2D::ReadbackRGBA8(); normal Render() path has zero WaitIdle).
    Result<void> idle = gDevice->WaitIdle();
    if (idle.IsErr()) {
        SetErrView(idle.GetError().message);
        return nullptr;
    }
    Result<void> r = gDevice->ReadTextureRGBA8TopLeft(
        gApp.ColorTexture(), 0u, Span<uint8_t>(gReadbackRgba.Data(), expected));
    if (r.IsErr()) {
        SetErrView(r.GetError().message);
        return nullptr;
    }
    return gReadbackRgba.Data();
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_width() {
    return static_cast<int>(gWidth);
}

EMSCRIPTEN_KEEPALIVE int nova_b2d_height() {
    return static_cast<int>(gHeight);
}

EMSCRIPTEN_KEEPALIVE const char* nova_b2d_snapshot_json() {
    if (!gInitialized || !gDevice) {
        snprintf(gJsonBuf, sizeof(gJsonBuf), "{\"ok\":false,\"error\":\"not_initialized\"}");
        return gJsonBuf;
    }
    const BudgetAppSnapshot s = gApp.Snapshot();
    const WorldState& w = s.world;
    ui::UiDomSnapshot dom{};
    const bool domOk = gApp.CaptureDomSnapshot(dom).IsOk();

    JsonWriter jw(gJsonBuf, sizeof(gJsonBuf));
    char tmp[640]{};
    jw.Raw("{\"ok\":true,");
    snprintf(tmp, sizeof(tmp),
             "\"width\":%u,\"height\":%u,\"levelId\":%u,\"tick\":%u,\"score\":%d,\"scoreDelta\":%d,"
             "\"playerX\":%d,\"playerY\":%d,\"playerVx\":%d,\"playerVy\":%d,"
             "\"boostClicks\":%u,\"actionCount\":%u,\"lastBoostTick\":%d,\"ruleId\":%u,"
             "\"activeObjects\":%u,\"coinsCollected\":%u,\"gameOver\":%u,\"eventCount\":%u,"
             "\"worldKey\":\"%016llx\",\"rngState\":\"%016llx\",\"stateChecksum\":\"%016llx\",",
             gWidth, gHeight, w.levelId, w.tick, w.score, w.scoreDelta,
             w.playerX, w.playerY, w.playerVx, w.playerVy,
             w.boostClicks, w.actionCount, w.lastBoostTick, w.ruleId,
             w.activeObjects, w.coinsCollected, w.gameOver, w.eventCount,
             static_cast<unsigned long long>(w.worldKey),
             static_cast<unsigned long long>(w.rngState),
             static_cast<unsigned long long>(w.stateChecksum));
    jw.Raw(tmp);

    jw.Raw("\"entities\":[");
    for (uint32_t i = 0u; i < kMaxWorldEntities; ++i) {
        if (i > 0u) jw.Char(',');
        const WorldEntity& e = w.entities[i];
        snprintf(tmp, sizeof(tmp),
                 "{\"x\":%d,\"y\":%d,\"vx\":%d,\"vy\":%d,\"kind\":%d,\"active\":%d,\"radius\":%d,\"value\":%d}",
                 e.x, e.y, e.vx, e.vy, e.kind, e.active, e.radius, e.value);
        jw.Raw(tmp);
    }
    jw.Raw("],");

    jw.Raw("\"script\":{\"tier\":");
    jw.Str(s.script.tierName);
    snprintf(tmp, sizeof(tmp),
             ",\"hasCompilerFrontend\":%s,\"supportsDynamicSwap\":%s,\"compilerEntryCount\":%d,"
             "\"sourceReadCount\":%d,\"loadedRuleId\":%u,\"swapCount\":%u,\"hostEventsReceived\":%u},",
             s.script.hasCompilerFrontend ? "true" : "false",
             s.script.supportsDynamicSwap ? "true" : "false",
             s.script.compilerEntryCount, s.script.sourceReadCount,
             s.script.loadedRuleId, s.script.swapCount, s.script.hostEventsReceived);
    jw.Raw(tmp);

    snprintf(tmp, sizeof(tmp),
             "\"restartCount\":%u,\"simTick\":%llu,\"fixedStepEvents\":%u,"
             "\"boostOffsetY\":%.4f,\"pulseScale\":%.4f,"
             "\"vfxAliveParticles\":%u,\"vfxTrailPoints\":%u,\"vfxFingerprint\":\"%016llx\","
             "\"uiDrawCommands\":%u,\"uiActiveTextures\":%u,\"uiGlyphsRasterized\":%llu,"
             "\"uiRasterizerBackend\":%u,\"domOverflowCount\":%u,",
             s.restartCount,
             static_cast<unsigned long long>(s.simTick),
             s.fixedStepEvents,
             static_cast<double>(s.boostOffsetY),
             static_cast<double>(s.pulseScale),
             s.vfxAliveParticles, s.vfxTrailPoints,
             static_cast<unsigned long long>(s.vfxFingerprint),
             s.uiDrawCommands, s.uiActiveTextures,
             static_cast<unsigned long long>(s.uiGlyphsRasterized),
             s.uiRasterizerBackend,
             domOk ? dom.overflowCount : 999u);
    jw.Raw(tmp);

    jw.Raw("\"titleUtf8\":"); jw.Str(s.titleUtf8); jw.Raw(",");
    jw.Raw("\"scoreTextUtf8\":"); jw.Str(s.scoreTextUtf8); jw.Raw(",");
    jw.Raw("\"statusTextUtf8\":"); jw.Str(s.statusTextUtf8); jw.Raw(",");
    jw.Raw("\"rects\":{\"hudBar\":"); jw.Rect(s.hudBarRect);
    jw.Raw(",\"hudTitle\":"); jw.Rect(s.hudTitleRect);
    jw.Raw(",\"hudScore\":"); jw.Rect(s.hudScoreRect);
    jw.Raw(",\"hudStatus\":"); jw.Rect(s.hudStatusRect);
    jw.Raw(",\"boostBtn\":"); jw.Rect(s.boostBtnRect);
    jw.Raw(",\"restartBtn\":"); jw.Rect(s.restartBtnRect);
    jw.Raw("},");

    const rhi::webgl2::WebGL2ContextInfo& gl = gDevice->GetContextInfo();
    const uint32_t glErr = gDevice->PollGlError();
    snprintf(tmp, sizeof(tmp),
             "\"renderStats\":{\"batchCount\":%u,\"drawCalls\":%u,\"instancedDraws\":%u,\"meshDraws\":%u},"
             "\"webgl2\":{\"isWebGL2\":%s,\"glError\":%u,\"contextLost\":%s}}",
             s.lastRenderStats.batchCount, s.lastRenderStats.drawCalls,
             s.lastRenderStats.instancedDraws, s.lastRenderStats.meshDraws,
             gl.isWebGL2 ? "true" : "false",
             glErr,
             gDevice->IsContextLost() ? "true" : "false");
    jw.Raw(tmp);
    return gJsonBuf;
}

EMSCRIPTEN_KEEPALIVE const char* nova_b2d_last_error() {
    return gLastError;
}

} // extern "C"
} // namespace nova::budget2d
