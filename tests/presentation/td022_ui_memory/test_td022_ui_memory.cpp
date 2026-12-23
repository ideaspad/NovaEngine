#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "ui.hpp"

namespace {

using namespace nova;
using namespace nova::ui;

int g_checks = 0;
int g_failures = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL [%s] line %d: %s\n", unit, line, expr);
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

[[nodiscard]] uint64_t NowNs() noexcept {
    struct timespec ts {};
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        return 0u;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

void SortU64(uint64_t* data, size_t n) noexcept {
    // Simple insertion/shell sort (zero STL, ADR-0012).
    for (size_t gap = n / 2u; gap > 0u; gap /= 2u) {
        for (size_t i = gap; i < n; ++i) {
            const uint64_t tmp = data[i];
            size_t j = i;
            while (j >= gap && data[j - gap] > tmp) {
                data[j] = data[j - gap];
                j -= gap;
            }
            data[j] = tmp;
        }
    }
}

struct LatencyStats {
    uint64_t p50Ns = 0u;
    uint64_t p95Ns = 0u;
    uint64_t p99Ns = 0u;
    uint64_t maxNs = 0u;
};

[[nodiscard]] LatencyStats ComputeLatencyStats(Array<uint64_t>& samples) noexcept {
    LatencyStats out{};
    const size_t n = samples.Size();
    if (n == 0u) {
        return out;
    }
    SortU64(samples.Data(), n);
    auto pct = [&](size_t num, size_t den) -> uint64_t {
        size_t idx = (n * num + den - 1u) / den;
        if (idx > 0u) {
            --idx;
        }
        if (idx >= n) {
            idx = n - 1u;
        }
        return samples.Data()[idx];
    };
    out.p50Ns = pct(50u, 100u);
    out.p95Ns = pct(95u, 100u);
    out.p99Ns = pct(99u, 100u);
    out.maxNs = samples.Data()[n - 1u];
    return out;
}

struct TestUiFixture {
    HeapAllocator heap{};
    AllocatorContext allocator = MakeAllocatorContext(heap);
    Unique<rhi::NullDevice> device;
    render::Graphics2D g2d;

    bool Init() noexcept {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        auto devRes = rhi::NullDevice::Create(allocator, desc);
        if (devRes.IsErr()) {
            return false;
        }
        device = std::move(devRes.Value());
        return g2d.Initialize(allocator, 2048u, 16384u, 32768u).IsOk();
    }
};

static const char* kBaseRcss =
    "body { font-family: NovaCJK; font-size: 16px; width: 100%; height: 100%; }\n"
    ".box { display: block; width: 1200px; background-color: #182030; color: #ffffff; padding: 4px; }\n"
    ".row { display: block; width: 1180px; height: 18px; background-color: #223044; margin-bottom: 1px; }\n"
    ".lbl { display: block; width: 1180px; color: #f0f4ff; }\n";

bool AppendStr(Array<char>& buf, const char* s) noexcept {
    const size_t len = strlen(s);
    if (buf.Size() + len + 1u > buf.Capacity()) {
        const size_t nextCap = (buf.Capacity() * 2u + len + 256u);
        if (!buf.Reserve(nextCap)) {
            return false;
        }
    }
    for (size_t i = 0; i < len; ++i) {
        (void)buf.TryPushBack(s[i]);
    }
    return true;
}

void BuildGridRml(Array<char>& out, uint32_t rows, uint32_t seed) noexcept {
    out.Clear();
    (void)AppendStr(out, "<rml><head><link type=\"text/rcss\" href=\"td022.rcss\"/></head><body><div class=\"box\">");
    char line[160]{};
    for (uint32_t r = 0; r < rows; ++r) {
        snprintf(line, sizeof(line), "<div class=\"row\">Row %04u Val %06u AlphaBetaGamma</div>", r,
                 seed * 97u + r);
        (void)AppendStr(out, line);
    }
    (void)AppendStr(out, "</div></body></rml>");
    (void)out.TryPushBack('\0');
}

void BuildDynamicText(Array<char>& out, uint32_t repeatSegments, uint32_t frameSeed) noexcept {
    out.Clear();
    char seg[64]{};
    for (uint32_t i = 0; i < repeatSegments; ++i) {
        snprintf(seg, sizeof(seg), "S%05u_%02u ", frameSeed + i, i % 97u);
        (void)AppendStr(out, seg);
    }
    (void)out.TryPushBack('\0');
}

// ----------------------------------------------------------------------------
// Unit 1: Verify in-frame drawn and GPU-bound slots are NEVER prematurely reused
// ----------------------------------------------------------------------------
void TestTd022GpuAndInFrameLifetime() noexcept {
    TestUiFixture fx;
    CHECK("TD022-LIFETIME", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.meshSubmitMode = UiMeshSubmitMode::ExternalGpuBuffers;
    CHECK("TD022-LIFETIME", ui.Initialize(cfg).IsOk());
    CHECK("TD022-LIFETIME", ui.SetMemoryFile(StringView("td022.rcss"), StringView(kBaseRcss)).IsOk());

    auto ctxRes = ui.CreateContext(StringView("lifetime"), 1280, 720, 1.0f);
    CHECK("TD022-LIFETIME", ctxRes.IsOk());
    const UiContextHandle ctx = ctxRes.Value();

    Array<char> rml1(fx.allocator);
    Array<char> rml2(fx.allocator);
    Array<char> rml3(fx.allocator);
    BuildGridRml(rml1, 12u, 1u);
    BuildGridRml(rml2, 12u, 2u);
    BuildGridRml(rml3, 12u, 3u);

    auto doc1Res = ui.LoadDocumentFromMemory(ctx, StringView(rml1.Data(), rml1.Size() - 1u), StringView("d1.rml"));
    CHECK("TD022-LIFETIME", doc1Res.IsOk());
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    CHECK("TD022-LIFETIME", ui.UpdateContext(ctx).IsOk());
    CHECK("TD022-LIFETIME", ui.RenderContext(ctx, &fx.g2d).IsOk());

    const UiRenderStats s1 = ui.GetRenderStats();
    const size_t buffersAfterD1 = fx.device->LiveBufferCount();
    CHECK("TD022-LIFETIME", s1.activeGeometries > 0u);
    CHECK("TD022-LIFETIME", buffersAfterD1 >= s1.activeGeometries * 2u);

    // Record handles drawn in current frame before NotifyFrameSubmitted.
    Array<uint64_t> drawnD1Handles(fx.allocator);
    const Span<const UiDrawRecord> draws1 = ui.LastFrameDraws();
    CHECK("TD022-LIFETIME", !draws1.IsEmpty());
    for (size_t i = 0; i < draws1.Size(); ++i) {
        (void)drawnD1Handles.TryPushBack(draws1[i].geometryHandle);
        CHECK("TD022-LIFETIME", draws1[i].vertexBuffer.IsValid() && draws1[i].indexBuffer.IsValid());
    }

    // Close D1 BEFORE NotifyFrameSubmitted: slots have drawnInCurrentFrame=true and valid GPU buffers.
    CHECK("TD022-LIFETIME", ui.CloseDocument(ctx, doc1Res.Value()).IsOk());
    CHECK("TD022-LIFETIME", ui.UpdateContext(ctx).IsOk());
    CHECK("TD022-LIFETIME", fx.device->LiveBufferCount() == buffersAfterD1);
    CHECK("TD022-LIFETIME", ui.GetRenderStats().deferredPendingGeometries >= s1.activeGeometries * 2u);

    // Immediately compile D2 in the same frame BEFORE NotifyFrameSubmitted -> MUST NOT reuse any D1 slot index!
    auto doc2Res = ui.LoadDocumentFromMemory(ctx, StringView(rml2.Data(), rml2.Size() - 1u), StringView("d2.rml"));
    CHECK("TD022-LIFETIME", doc2Res.IsOk());
    CHECK("TD022-LIFETIME", ui.UpdateContext(ctx).IsOk());
    CHECK("TD022-LIFETIME", ui.RenderContext(ctx, &fx.g2d).IsOk());
    const Span<const UiDrawRecord> draws2 = ui.LastFrameDraws();
    CHECK("TD022-LIFETIME", !draws2.IsEmpty());
    uint32_t inFrameSlotCollisions = 0u;
    for (size_t i = 0; i < draws2.Size(); ++i) {
        const uint32_t slot2 = static_cast<uint32_t>(draws2[i].geometryHandle & 0xFFFu);
        for (size_t j = 0; j < drawnD1Handles.Size(); ++j) {
            const uint32_t slot1 = static_cast<uint32_t>(drawnD1Handles[j] & 0xFFFu);
            if (slot2 == slot1) {
                ++inFrameSlotCollisions;
            }
        }
    }
    CHECK("TD022-LIFETIME", inFrameSlotCollisions == 0u);
    CHECK("TD022-LIFETIME", fx.device->LiveBufferCount() > buffersAfterD1);

    // Submit an in-flight command buffer (NOT completed yet) and notify frame submitted.
    rhi::CommandEncoder enc;
    CHECK("TD022-LIFETIME", enc.Initialize(*fx.device, fx.allocator).IsOk());
    auto cbRes = enc.Finish();
    CHECK("TD022-LIFETIME", cbRes.IsOk());
    auto tokRes = fx.device->Submit(cbRes.Value());
    CHECK("TD022-LIFETIME", tokRes.IsOk() && !fx.device->IsComplete(tokRes.Value()));
    const rhi::SubmissionToken tok = tokRes.Value();
    ui.NotifyFrameSubmitted(tok);

    // D1's GPU buffers are now in DeferredDeletionQueue awaiting `tok`; GPU buffers must remain live!
    CHECK("TD022-LIFETIME", ui.CollectDeferredDeletions(tok) == 0u);
    CHECK("TD022-LIFETIME", ui.GetRenderStats().deferredPendingGeometries >= s1.activeGeometries * 2u);
    const size_t buffersWhileInFlight = fx.device->LiveBufferCount();
    CHECK("TD022-LIFETIME", buffersWhileInFlight > buffersAfterD1);

    // Close D2 while tok is still in-flight and open D3.
    CHECK("TD022-LIFETIME", ui.CloseDocument(ctx, doc2Res.Value()).IsOk());
    auto doc3Res = ui.LoadDocumentFromMemory(ctx, StringView(rml3.Data(), rml3.Size() - 1u), StringView("d3.rml"));
    CHECK("TD022-LIFETIME", doc3Res.IsOk());
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    CHECK("TD022-LIFETIME", ui.UpdateContext(ctx).IsOk());
    CHECK("TD022-LIFETIME", ui.RenderContext(ctx, &fx.g2d).IsOk());
    CHECK("TD022-LIFETIME", ui.GetRenderStats().submissionRejections == 0u);

    // Complete GPU submission and collect deferred deletions -> D1 & D2 GPU buffers now safely freed.
    fx.device->CompleteSubmissionsUpTo(tok.value);
    const size_t reclaimed = ui.CollectDeferredDeletions(tok);
    CHECK("TD022-LIFETIME", reclaimed >= s1.activeGeometries * 2u);
    CHECK("TD022-LIFETIME", ui.GetRenderStats().deferredPendingGeometries == 0u);

    // Run built-in invalid index & stale texture self-tests.
    auto idxTest = ui.TestInvalidIndexRejection();
    auto staleTest = ui.TestStaleTextureRejection();
    CHECK("TD022-LIFETIME", idxTest.IsOk() && idxTest.Value());
    CHECK("TD022-LIFETIME", staleTest.IsOk() && staleTest.Value().staleRejected && staleTest.Value().newAccepted);

    CHECK("TD022-LIFETIME", ui.CloseDocument(ctx, doc3Res.Value()).IsOk());
    ui.NotifyFrameSubmitted(tok);
    (void)ui.CollectDeferredDeletions(tok);
    ui.Shutdown();
    CHECK("TD022-LIFETIME", fx.device->LiveBufferCount() == 0u);
    printf("PASS TD022-LIFETIME in_frame_collisions=%u deferred_reclaimed=%zu\n", inFrameSlotCollisions, reclaimed);
}

// ----------------------------------------------------------------------------
// Unit 2 & 3: Real UiSystem (CpuTransformed) dynamic small/large/oversize +
// window close/reopen memory & frame-tail measurement
// ----------------------------------------------------------------------------
void TestTd022LiveUiDynamicAndCloseReopen() noexcept {
    TestUiFixture fx;
    CHECK("TD022-LIVE", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    CHECK("TD022-LIVE", ui.Initialize(cfg).IsOk());
    CHECK("TD022-LIVE", ui.SetMemoryFile(StringView("td022.rcss"), StringView(kBaseRcss)).IsOk());

    auto ctxRes = ui.CreateContext(StringView("live_dyn"), 1280, 720, 1.0f);
    CHECK("TD022-LIVE", ctxRes.IsOk());
    const UiContextHandle ctx = ctxRes.Value();

    // Create a persistent HUD doc with a single dynamic label + ability to open/close a heavy window.
    const char* hudRml =
        "<rml><head><link type=\"text/rcss\" href=\"td022.rcss\"/></head>"
        "<body><div class=\"box\"><div id=\"dyn_lbl\" class=\"lbl\">init</div></div></body></rml>";
    auto hudDocRes = ui.LoadDocumentFromMemory(ctx, StringView(hudRml), StringView("hud.rml"));
    CHECK("TD022-LIVE", hudDocRes.IsOk());
    const UiDocumentHandle hudDoc = hudDocRes.Value();

    auto renderOnce = [&]() -> uint64_t {
        const uint64_t t0 = NowNs();
        ui.BeginFrame();
        fx.g2d.BeginFrame();
        CHECK("TD022-LIVE", ui.UpdateContext(ctx, 1.0 / 60.0).IsOk());
        CHECK("TD022-LIVE", ui.RenderContext(ctx, &fx.g2d).IsOk());
        ui.NotifyFrameSubmitted({});
        const uint64_t t1 = NowNs();
        return t1 >= t0 ? (t1 - t0) : 0u;
    };

    // Resolve dyn_lbl element handle.
    (void)renderOnce();
    auto lblRes = ui.FindElementById(ctx, hudDoc, StringView("dyn_lbl"));
    CHECK("TD022-LIVE", lblRes.IsOk() && lblRes.Value().IsValid());
    const UiElementHandle lblHandle = lblRes.Value();

    Array<char> textBuf(fx.allocator);
    Array<char> heavyRml(fx.allocator);
    BuildGridRml(heavyRml, 120u, 1u);

    // Scenario A: Fixed-size baseline (200 frames, continuous cache misses)
    {
        Array<uint64_t> times(fx.allocator);
        (void)times.Reserve(200u);
        size_t warmBytes = 0u;
        size_t peakBytes = 0u;
        const auto sBefore = ui.GetRenderStats();
        for (uint32_t f = 0; f < 200u; ++f) {
            BuildDynamicText(textBuf, 2u, 1000u + f);
            CHECK("TD022-LIVE", ui.SetElementText(lblHandle, StringView(textBuf.Data(), textBuf.Size() - 1u)).IsOk());
            (void)times.TryPushBack(renderOnce());
            const size_t cur = fx.heap.ActiveBytes();
            if (cur > peakBytes) {
                peakBytes = cur;
            }
            if (f == 40u) {
                warmBytes = cur;
            }
        }
        const auto sAfter = ui.GetRenderStats();
        const LatencyStats lat = ComputeLatencyStats(times);
        const size_t finalBytes = fx.heap.ActiveBytes();
        CHECK("TD022-LIVE", sAfter.submissionRejections == 0u);
        CHECK("TD022-LIVE", finalBytes <= warmBytes + 65536u);
        printf("TD022_LIVE scenario=fixed_size frames=200 compiled=%u hits=%llu warmBytes=%zu finalBytes=%zu "
               "peakBytes=%zu activeSlots=%u p50Ns=%llu p95Ns=%llu p99Ns=%llu maxNs=%llu\n",
               sAfter.compiledGeometries - sBefore.compiledGeometries,
               static_cast<unsigned long long>(sAfter.geometryCacheHits - sBefore.geometryCacheHits), warmBytes,
               finalBytes, peakBytes, sAfter.activeGeometries, static_cast<unsigned long long>(lat.p50Ns),
               static_cast<unsigned long long>(lat.p95Ns), static_cast<unsigned long long>(lat.p99Ns),
               static_cast<unsigned long long>(lat.maxNs));
    }

    // Scenario B: Open heavy 120-row window -> close -> reload HUD -> alternating small(2 seg) /
    // large(24 seg) / oversize(96 seg) continuous cache misses for 180 frames -> reopen & close window 20 times.
    {
        auto heavyDocRes = ui.LoadDocumentFromMemory(ctx, StringView(heavyRml.Data(), heavyRml.Size() - 1u),
                                                     StringView("heavy.rml"));
        CHECK("TD022-LIVE", heavyDocRes.IsOk());
        (void)renderOnce();
        const uint32_t activeWithHeavy = ui.GetRenderStats().activeGeometries;
        CHECK("TD022-LIVE", activeWithHeavy > 100u);
        CHECK("TD022-LIVE", ui.CloseDocument(ctx, heavyDocRes.Value()).IsOk());
        (void)renderOnce();

        // Re-open dynamic HUD document after closing the heavy window.
        auto hud2Res = ui.LoadDocumentFromMemory(ctx, StringView(hudRml), StringView("hud2.rml"));
        CHECK("TD022-LIVE", hud2Res.IsOk());
        const UiDocumentHandle hud2Doc = hud2Res.Value();
        (void)renderOnce();
        auto lbl2Res = ui.FindElementById(ctx, hud2Doc, StringView("dyn_lbl"));
        CHECK("TD022-LIVE", lbl2Res.IsOk() && lbl2Res.Value().IsValid());
        const UiElementHandle lbl2Handle = lbl2Res.Value();
        const uint32_t activeAfterClose = ui.GetRenderStats().activeGeometries;
        CHECK("TD022-LIVE", activeAfterClose > 0u && activeAfterClose < activeWithHeavy);

        Array<uint64_t> times(fx.allocator);
        (void)times.Reserve(180u);
        size_t curve[9]{};
        size_t peakBytes = 0u;
        const size_t startBytes = fx.heap.ActiveBytes();
        const auto sBefore = ui.GetRenderStats();
        for (uint32_t f = 0; f < 180u; ++f) {
            const uint32_t segs = (f % 3u == 0u) ? 2u : ((f % 3u == 1u) ? 24u : 96u);
            BuildDynamicText(textBuf, segs, 10000u + f * 13u);
            CHECK("TD022-LIVE", ui.SetElementText(lbl2Handle, StringView(textBuf.Data(), textBuf.Size() - 1u)).IsOk());
            (void)times.TryPushBack(renderOnce());
            const size_t cur = fx.heap.ActiveBytes();
            if (cur > peakBytes) {
                peakBytes = cur;
            }
            if ((f + 1u) % 20u == 0u) {
                curve[(f + 1u) / 20u - 1u] = cur;
            }
        }
        const auto sAfter = ui.GetRenderStats();
        const LatencyStats lat = ComputeLatencyStats(times);
        const size_t finalBytes = fx.heap.ActiveBytes();
        CHECK("TD022-LIVE", sAfter.submissionRejections == 0u);
        CHECK("TD022-LIVE", sAfter.compiledGeometries - sBefore.compiledGeometries >= 180u);
        // With TD-022 virgin-aware large-mesh reuse, total growth stays bounded (< 256 KiB vs ~1.13 MiB pre-fix).
        CHECK("TD022-LIVE", finalBytes <= startBytes + 262144u);
        CHECK("TD022-LIVE", curve[8] <= curve[1] + 131072u);
        // Reclaiming tiny background quads too eagerly would evict the static HUD.
        CHECK("TD022-LIVE", sAfter.geometryCacheHits - sBefore.geometryCacheHits >= 160u);
        printf("TD022_LIVE scenario=close_then_alternating_dyn frames=180 compiled=%u hits=%llu startBytes=%zu "
               "finalBytes=%zu peakBytes=%zu growthBytes=%zd activeSlots=%u p50Ns=%llu p95Ns=%llu p99Ns=%llu "
               "maxNs=%llu\n",
               sAfter.compiledGeometries - sBefore.compiledGeometries,
               static_cast<unsigned long long>(sAfter.geometryCacheHits - sBefore.geometryCacheHits), startBytes,
               finalBytes, peakBytes,
               static_cast<ptrdiff_t>(finalBytes) - static_cast<ptrdiff_t>(startBytes), sAfter.activeGeometries,
               static_cast<unsigned long long>(lat.p50Ns), static_cast<unsigned long long>(lat.p95Ns),
               static_cast<unsigned long long>(lat.p99Ns), static_cast<unsigned long long>(lat.maxNs));
        printf("TD022_LIVE_CURVE scenario=close_then_alternating_dyn");
        for (uint32_t c = 0; c < 9u; ++c) {
            printf(" f%u=%zu", (c + 1u) * 20u, curve[c]);
        }
        printf("\n");

        CHECK("TD022-LIVE", ui.CloseDocument(ctx, hud2Doc).IsOk());
        (void)renderOnce();
        CHECK("TD022-LIVE", ui.GetRenderStats().activeGeometries == 0u);

        // Repeated window close/reopen stability check (20 cycles).
        size_t bytesCycle5 = 0u;
        size_t bytesCycle20 = 0u;
        for (uint32_t cycle = 0; cycle < 20u; ++cycle) {
            BuildGridRml(heavyRml, 60u, 500u + cycle);
            auto d = ui.LoadDocumentFromMemory(ctx, StringView(heavyRml.Data(), heavyRml.Size() - 1u),
                                               StringView("reopen.rml"));
            CHECK("TD022-LIVE", d.IsOk());
            (void)renderOnce();
            CHECK("TD022-LIVE", ui.CloseDocument(ctx, d.Value()).IsOk());
            (void)renderOnce();
            if (cycle == 4u) {
                bytesCycle5 = fx.heap.ActiveBytes();
            }
            if (cycle == 19u) {
                bytesCycle20 = fx.heap.ActiveBytes();
            }
        }
        const uint32_t finalActiveAfterCycles = ui.GetRenderStats().activeGeometries;
        CHECK("TD022-LIVE", finalActiveAfterCycles == 0u);
        printf("TD022_REOPEN cycles=20 bytes_c5=%zu bytes_c20=%zu active_before=%u active_after=%u\n", bytesCycle5,
               bytesCycle20, activeAfterClose, finalActiveAfterCycles);
    }

    (void)hudDoc;
    ui.Shutdown();
    printf("PASS TD022-LIVE\n");
}

// ----------------------------------------------------------------------------
// Unit 4: Standalone A/B Benchmark — Reuse-ON vs Reuse-OFF on identical
// geometry stream (lookups, resizes, retained bytes, peak, frame tail, active)
// ----------------------------------------------------------------------------
struct SimSlot {
    bool alive = false;
    bool drawnInCurrentFrame = false;
    bool hasGpuBuffers = false;
    size_t vCap = 0u;
    size_t iCap = 0u;
    size_t i16Cap = 0u;
    uint32_t vCount = 0u;
    uint32_t iCount = 0u;
};

enum class ReusePolicy : uint8_t {
    ReuseOff = 0,          // Plain round-robin across kMaxSlots, no reuse window, no capacity lookahead
    ReuseOnBaseline = 1,   // Current rmlui_render_bridge.cpp:784 (skips lookahead when first.vCap == 0)
    ReuseOnVirginAware = 2 // Candidate fix: also searches fitting idle slots when first.vCap == 0 and idle exist
};

struct AbMetrics {
    uint64_t compiles = 0u;
    uint64_t lookups = 0u;
    uint64_t maxLookupPerCompile = 0u;
    uint64_t resizes = 0u;
    uint64_t retainedBytes = 0u;
    uint64_t peakRetainedBytes = 0u;
    uint32_t activeSlots = 0u;
    uint32_t prematureReuseViolations = 0u;
    LatencyStats frameLatency{};
    uint64_t curve[6]{};
};

class GeometrySlotPoolSim {
public:
    static constexpr uint32_t kMaxSlots = 2048u;
    static constexpr uint32_t kTransientSlots = 64u;
    static constexpr uint32_t kLookaheadLimit = 256u;
    static constexpr uint64_t kVertexBytes = 20u; // sizeof(render::Vertex2D)
    static constexpr uint64_t kIdx32Bytes = 4u;
    static constexpr uint64_t kIdx16Bytes = 2u;

    explicit GeometrySlotPoolSim(ReusePolicy policy) noexcept : m_policy(policy) { Reset(); }

    void Reset() noexcept {
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            m_slots[i] = SimSlot{};
        }
        m_freeCursor = 0u;
        m_cpuReuseEnd = 0u;
        m_active = 0u;
        m_releasedWithCap = 0u;
        m_compiles = 0u;
        m_lookups = 0u;
        m_maxLookup = 0u;
        m_resizes = 0u;
        m_retainedBytes = 0u;
        m_peakRetainedBytes = 0u;
        m_prematureViolations = 0u;
    }

    [[nodiscard]] uint32_t Compile(uint32_t vCount, uint32_t iCount) noexcept {
        ++m_compiles;
        const bool reuseOn = (m_policy != ReusePolicy::ReuseOff);
        if (reuseOn) {
            const uint32_t workingSet = 2u * (m_active + 1u) + kTransientSlots;
            if (workingSet > m_cpuReuseEnd) {
                m_cpuReuseEnd = workingSet < kMaxSlots ? workingSet : kMaxSlots;
            }
            if (m_freeCursor >= m_cpuReuseEnd) {
                m_freeCursor = 0u;
            }
        }

        uint64_t stepLookups = 0u;
        uint32_t freeSlot = kMaxSlots;
        for (uint32_t count = 0; count < kMaxSlots; ++count) {
            const uint32_t i = m_freeCursor;
            m_freeCursor = (m_freeCursor + 1u) % kMaxSlots;
            ++stepLookups;
            if (!m_slots[i].alive && !m_slots[i].drawnInCurrentFrame && !m_slots[i].hasGpuBuffers) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot >= kMaxSlots) {
            return kMaxSlots;
        }

        auto fits = [vCount, iCount](const SimSlot& s) noexcept {
            return s.vCap >= vCount && s.iCap >= iCount && (vCount > UINT16_MAX || s.i16Cap >= iCount);
        };

        if (m_policy == ReusePolicy::ReuseOnBaseline) {
            const SimSlot& first = m_slots[freeSlot];
            if (first.vCap != 0u && !fits(first)) {
                uint32_t next = m_freeCursor;
                size_t best = SIZE_MAX;
                for (uint32_t n = 0u; n < m_cpuReuseEnd && n < kLookaheadLimit; ++n) {
                    if (next >= m_cpuReuseEnd) {
                        next = 0u;
                    }
                    ++stepLookups;
                    const SimSlot& other = m_slots[next];
                    if (!other.alive && !other.drawnInCurrentFrame && !other.hasGpuBuffers && other.vCap < best &&
                        fits(other)) {
                        freeSlot = next;
                        best = other.vCap;
                        if (best == vCount) {
                            break;
                        }
                    }
                    ++next;
                }
            }
        } else if (m_policy == ReusePolicy::ReuseOnVirginAware) {
            // Exact mirror of the TD-022 audited fix in rmlui_render_bridge.cpp:
            // reuse fitting idle slots for nontrivial meshes once >=2 cached copies exist
            // (preserving 2-way ABA cache hits while preventing unbounded virgin-slot growth).
            const SimSlot& first = m_slots[freeSlot];
            const bool firstIsVirgin = (first.vCap == 0u);
            const bool isLargeMesh = (vCount >= 128u || iCount >= 192u);
            const bool searchUnused = isLargeMesh ||
                vCount * kVertexBytes + iCount * (kIdx32Bytes + kIdx16Bytes) >= 1024u;
            if (!fits(first) && (!firstIsVirgin || (searchUnused && m_releasedWithCap > 0u))) {
                const uint32_t scanLimit =
                    isLargeMesh ? m_cpuReuseEnd : (m_cpuReuseEnd < kLookaheadLimit ? m_cpuReuseEnd : kLookaheadLimit);
                const size_t maxVirginCap =
                    (vCount <= SIZE_MAX / 4u) ? (static_cast<size_t>(vCount) * 4u + 64u) : SIZE_MAX;
                uint32_t next = m_freeCursor;
                uint32_t bestSlot = freeSlot;
                size_t best = SIZE_MAX;
                uint32_t virginFitCount = 0u;
                for (uint32_t n = 0u; n < scanLimit; ++n) {
                    if (next >= m_cpuReuseEnd) {
                        next = 0u;
                    }
                    ++stepLookups;
                    const SimSlot& other = m_slots[next];
                    if (!other.alive && !other.drawnInCurrentFrame && !other.hasGpuBuffers && fits(other) &&
                        (!firstIsVirgin || other.vCap <= maxVirginCap)) {
                        if (firstIsVirgin) {
                            ++virginFitCount;
                        }
                        if (other.vCap < best) {
                            bestSlot = next;
                            best = other.vCap;
                        }
                        if (best == vCount && (!firstIsVirgin || virginFitCount >= 2u)) {
                            break;
                        }
                    }
                    ++next;
                }
                if (!firstIsVirgin || virginFitCount >= 2u) {
                    freeSlot = bestSlot;
                }
            }
        }

        m_lookups += stepLookups;
        if (stepLookups > m_maxLookup) {
            m_maxLookup = stepLookups;
        }

        SimSlot& slot = m_slots[freeSlot];
        if (slot.alive || slot.drawnInCurrentFrame || slot.hasGpuBuffers) {
            ++m_prematureViolations;
        }
        if (slot.vCap > 0u && m_releasedWithCap > 0u) {
            --m_releasedWithCap;
        }
        auto growCap = [&](size_t& cap, size_t need, uint64_t elemBytes) noexcept {
            if (need > cap) {
                const uint64_t delta = static_cast<uint64_t>(need - cap) * elemBytes;
                m_retainedBytes += delta;
                cap = need;
                ++m_resizes;
            }
        };
        growCap(slot.vCap, vCount, kVertexBytes);
        growCap(slot.iCap, iCount, kIdx32Bytes);
        if (vCount <= UINT16_MAX) {
            growCap(slot.i16Cap, iCount, kIdx16Bytes);
        }
        if (m_retainedBytes > m_peakRetainedBytes) {
            m_peakRetainedBytes = m_retainedBytes;
        }
        slot.alive = true;
        slot.vCount = vCount;
        slot.iCount = iCount;
        ++m_active;
        return freeSlot;
    }

    void MarkDrawnAndGpuBound(uint32_t slotIdx) noexcept {
        if (slotIdx < kMaxSlots && m_slots[slotIdx].alive) {
            m_slots[slotIdx].drawnInCurrentFrame = true;
            m_slots[slotIdx].hasGpuBuffers = true;
        }
    }

    void ClearGpuFrame(uint32_t slotIdx) noexcept {
        if (slotIdx < kMaxSlots) {
            m_slots[slotIdx].drawnInCurrentFrame = false;
            m_slots[slotIdx].hasGpuBuffers = false;
        }
    }

    void Release(uint32_t slotIdx) noexcept {
        if (slotIdx < kMaxSlots && m_slots[slotIdx].alive) {
            m_slots[slotIdx].alive = false;
            if (m_slots[slotIdx].vCap > 0u) {
                ++m_releasedWithCap;
            }
            if (m_active > 0u) {
                --m_active;
            }
        }
    }

    [[nodiscard]] AbMetrics Snapshot() const noexcept {
        AbMetrics m{};
        m.compiles = m_compiles;
        m.lookups = m_lookups;
        m.maxLookupPerCompile = m_maxLookup;
        m.resizes = m_resizes;
        m.retainedBytes = m_retainedBytes;
        m.peakRetainedBytes = m_peakRetainedBytes;
        m.activeSlots = m_active;
        m.prematureReuseViolations = m_prematureViolations;
        return m;
    }

private:
    ReusePolicy m_policy = ReusePolicy::ReuseOff;
    FixedArray<SimSlot, kMaxSlots> m_slots{};
    uint32_t m_freeCursor = 0u;
    uint32_t m_cpuReuseEnd = 0u;
    uint32_t m_active = 0u;
    uint32_t m_releasedWithCap = 0u;
    uint64_t m_compiles = 0u;
    uint64_t m_lookups = 0u;
    uint64_t m_maxLookup = 0u;
    uint64_t m_resizes = 0u;
    uint64_t m_retainedBytes = 0u;
    uint64_t m_peakRetainedBytes = 0u;
    uint32_t m_prematureViolations = 0u;
};

[[nodiscard]] AbMetrics RunAbScenario(AllocatorContext alloc, ReusePolicy policy, uint32_t scenarioId) noexcept {
    // 3 rounds to measure stable frame tail (P50/P95/P99/max) and final deterministic counters.
    constexpr uint32_t kFrames = 600u;
    Array<uint64_t> frameTimes(alloc);
    (void)frameTimes.Reserve(kFrames * 3u);
    AbMetrics last{};

    for (uint32_t round = 0; round < 3u; ++round) {
        GeometrySlotPoolSim sim(policy);
        Array<uint32_t> windowSlots(alloc);
        (void)windowSlots.Reserve(256u);
        uint32_t hudSlot = GeometrySlotPoolSim::kMaxSlots;
        uint32_t gpuHeldSlot = GeometrySlotPoolSim::kMaxSlots;

        for (uint32_t f = 0; f < kFrames; ++f) {
            const uint64_t t0 = NowNs();

            if (scenarioId == 0u) {
                // Fixed-size continuous cache miss (small 16v / 24i)
                if (hudSlot < GeometrySlotPoolSim::kMaxSlots) {
                    sim.Release(hudSlot);
                }
                hudSlot = sim.Compile(16u, 24u);
            } else if (scenarioId == 1u) {
                // Alternating small (8v) / large (512v) / oversize (4096v) continuous cache misses
                if (hudSlot < GeometrySlotPoolSim::kMaxSlots) {
                    sim.Release(hudSlot);
                }
                const uint32_t v = (f % 3u == 0u) ? 8u : ((f % 3u == 1u) ? 512u : 4096u);
                hudSlot = sim.Compile(v, (v / 2u) * 3u);
            } else {
                // Window close/reopen (160 small widgets) + alternating small / large / oversize + GPU-held guard
                if (f == 0u || f == 300u) {
                    for (uint32_t w = 0; w < 160u; ++w) {
                        const uint32_t s = sim.Compile(12u, 18u);
                        (void)windowSlots.TryPushBack(s);
                    }
                    // Mark slot 0 as in-frame drawn + GPU-bound during close/reopen stress.
                    if (!windowSlots.IsEmpty()) {
                        gpuHeldSlot = windowSlots.Data()[0];
                        sim.MarkDrawnAndGpuBound(gpuHeldSlot);
                    }
                } else if (f == 10u || f == 310u) {
                    for (size_t i = 0; i < windowSlots.Size(); ++i) {
                        sim.Release(windowSlots.Data()[i]);
                    }
                    windowSlots.Clear();
                } else if (f == 20u || f == 320u) {
                    if (gpuHeldSlot < GeometrySlotPoolSim::kMaxSlots) {
                        sim.ClearGpuFrame(gpuHeldSlot);
                        gpuHeldSlot = GeometrySlotPoolSim::kMaxSlots;
                    }
                }
                if (hudSlot < GeometrySlotPoolSim::kMaxSlots) {
                    sim.Release(hudSlot);
                }
                const uint32_t v = (f % 3u == 0u) ? 8u : ((f % 3u == 1u) ? 512u : 4096u);
                hudSlot = sim.Compile(v, (v / 2u) * 3u);
            }

            const uint64_t t1 = NowNs();
            (void)frameTimes.TryPushBack(t1 >= t0 ? (t1 - t0) : 0u);

            if ((f + 1u) % 100u == 0u) {
                last.curve[(f + 1u) / 100u - 1u] = sim.Snapshot().retainedBytes;
            }
        }
        if (hudSlot < GeometrySlotPoolSim::kMaxSlots) {
            sim.Release(hudSlot);
        }
        for (size_t i = 0; i < windowSlots.Size(); ++i) {
            sim.Release(windowSlots.Data()[i]);
        }
        if (gpuHeldSlot < GeometrySlotPoolSim::kMaxSlots) {
            sim.ClearGpuFrame(gpuHeldSlot);
        }
        AbMetrics snap = sim.Snapshot();
        for (uint32_t c = 0; c < 6u; ++c) {
            snap.curve[c] = last.curve[c];
        }
        last = snap;
    }
    last.frameLatency = ComputeLatencyStats(frameTimes);
    return last;
}

void TestTd022AbComparison() noexcept {
    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    const char* scenarioNames[3] = {"fixed_size", "alternating_small_large_oversize", "window_close_reopen_alternating"};
    const char* policyNames[3] = {"reuse_off", "reuse_on_pre_fix", "reuse_on_td022"};
    const ReusePolicy policies[3] = {ReusePolicy::ReuseOff, ReusePolicy::ReuseOnBaseline,
                                     ReusePolicy::ReuseOnVirginAware};

    for (uint32_t sc = 0; sc < 3u; ++sc) {
        AbMetrics results[3]{};
        for (uint32_t p = 0; p < 3u; ++p) {
            results[p] = RunAbScenario(alloc, policies[p], sc);
            CHECK("TD022-AB", results[p].prematureReuseViolations == 0u);
            CHECK("TD022-AB", results[p].activeSlots == 0u);
            printf("TD022_AB scenario=%s mode=%s compiles=%llu lookups=%llu maxLookup=%llu resizes=%llu "
                   "retainedBytes=%llu peakBytes=%llu activeSlots=%u premature=%u p50Ns=%llu p95Ns=%llu p99Ns=%llu "
                   "maxNs=%llu\n",
                   scenarioNames[sc], policyNames[p], static_cast<unsigned long long>(results[p].compiles),
                   static_cast<unsigned long long>(results[p].lookups),
                   static_cast<unsigned long long>(results[p].maxLookupPerCompile),
                   static_cast<unsigned long long>(results[p].resizes),
                   static_cast<unsigned long long>(results[p].retainedBytes),
                   static_cast<unsigned long long>(results[p].peakRetainedBytes), results[p].activeSlots,
                   results[p].prematureReuseViolations,
                   static_cast<unsigned long long>(results[p].frameLatency.p50Ns),
                   static_cast<unsigned long long>(results[p].frameLatency.p95Ns),
                   static_cast<unsigned long long>(results[p].frameLatency.p99Ns),
                   static_cast<unsigned long long>(results[p].frameLatency.maxNs));
            printf("TD022_AB_CURVE scenario=%s mode=%s", scenarioNames[sc], policyNames[p]);
            for (uint32_t c = 0; c < 6u; ++c) {
                printf(" f%u=%llu", (c + 1u) * 100u, static_cast<unsigned long long>(results[p].curve[c]));
            }
            printf("\n");
        }
        // Verify reuse_on improves dramatically over reuse_off on retained memory and resizes.
        CHECK("TD022-AB", results[1].retainedBytes < results[0].retainedBytes);
        CHECK("TD022-AB", results[1].resizes < results[0].resizes);
        CHECK("TD022-AB", results[2].retainedBytes <= results[1].retainedBytes);
        CHECK("TD022-AB", results[2].resizes <= results[1].resizes);
    }

    CHECK("TD022-AB", heap.ActiveCount() == 0u);
    printf("PASS TD022-AB\n");
}

} // namespace

int main() {
    TestTd022GpuAndInFrameLifetime();
    TestTd022LiveUiDynamicAndCloseReopen();
    TestTd022AbComparison();
    printf("NOVA_TD022_UI_MEMORY checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
