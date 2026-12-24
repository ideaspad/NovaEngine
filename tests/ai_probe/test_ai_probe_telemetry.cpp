#include <stdio.h>
#include <string.h>

#include "ai_probe.hpp"
#include "diagnostics.hpp"
#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::probe;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* label) noexcept {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        printf("FAIL: %s\n", label);
    }
}

bool Contains(StringView haystack, const char* needle) noexcept {
    if (needle == nullptr || needle[0] == '\0') {
        return true;
    }
    const size_t nlen = strlen(needle);
    if (haystack.Data() == nullptr || nlen > haystack.Size()) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

int main() {
    HeapAllocator allocator;
    uint64_t reqId = 0u;

    // 1. Backward compatibility: without TelemetryCollector registered, InspectSceneJson emits
    //    none of the optional Wave 1/2 subsystem telemetry sections.
    {
        LocalProbe probe;
        Config cfg{};
        cfg.sessionId = UINT64_C(0xC240000000000001);
        cfg.bundleDigest = UINT64_C(0x1122334455667788);
        cfg.profile = BuildProfile::Development;
        cfg.protocolVersion = 1u;
        cfg.permissions = kAll;
        cfg.local = true;
        cfg.buildId = StringView("nova-w3-probe-compat");

        auto opened = probe.Open(allocator.Context(), cfg, 42u);
        Check(opened.IsOk(), "C24-W3 open baseline probe");
        if (!opened) {
            return 1;
        }
        const Session session = opened.Value();
        auto baseline = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        Check(baseline.IsOk(), "C24-W3 baseline InspectSceneJson succeeds");
        if (baseline) {
            const StringView js = baseline.Value().View();
            Check(Contains(js, "\"sessionId\":") && Contains(js, "\"stats\":") && Contains(js, "\"entities\":") &&
                      Contains(js, "\"capture\":"),
                  "C24-W3 baseline retains all existing InspectSceneJson fields");
            Check(!Contains(js, "\"jobs\":") && !Contains(js, "\"uiTheme\":") && !Contains(js, "\"vfx\":") &&
                      !Contains(js, "\"scripting\":") && !Contains(js, "\"memoryResidency\":") &&
                      !Contains(js, "\"frameTiming\":") && !Contains(js, "\"renderBatchShader\":"),
                  "C24-W3/W10/W12 baseline omits optional telemetry sections when unregistered");
            printf("JSON_BASELINE %.*s\n", static_cast<int>(js.Size()), js.Data());
        }
        Check(probe.Close().IsOk(), "C24-W3 close baseline probe");
    }

    // 2. Partial registration, full registration, dynamic SetTelemetryCollector attach/detach,
    //    zero-alloc hot updates, and coexistence with DiagnosticsSources.
    {
        static diag::StructuredLogger logger;
        static diag::DiagnosticsServer metricsServer;
        diag::TelemetryCollector telemetry;
        logger.Reset();
        metricsServer.Reset();

        (void)metricsServer.RegisterMetric({1u, diag::MetricKind::Gauge, diag::MetricUnit::Milliseconds, "cpu.tick_ms", 1u});
        (void)metricsServer.Gauge(1u, 4.25);

        LocalProbe probe;
        Config cfg{};
        cfg.sessionId = UINT64_C(0xC240000000000002);
        cfg.bundleDigest = UINT64_C(0xAABBCCDDEEFF0011);
        cfg.profile = BuildProfile::Development;
        cfg.protocolVersion = 1u;
        cfg.permissions = kAll;
        cfg.local = true;
        cfg.buildId = StringView("nova-w3-probe-telemetry");
        cfg.diagnostics.logger = &logger;
        cfg.diagnostics.metricsServer = &metricsServer;
        cfg.diagnostics.telemetryCollector = &telemetry;

        auto opened = probe.Open(allocator.Context(), cfg, 777u);
        Check(opened.IsOk(), "C24-W3 open telemetry-wired probe");
        if (!opened) {
            return 2;
        }
        const Session session = opened.Value();

        // Empty collector attached -> no subsystem keys emitted yet, diagnostics intact.
        auto emptySnap = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        Check(emptySnap.IsOk(), "C24-W3 InspectSceneJson with empty collector succeeds");
        if (emptySnap) {
            const StringView js = emptySnap.Value().View();
            Check(Contains(js, "\"diagnostics\":") && Contains(js, "cpu.tick_ms"),
                  "C24-W3 existing diagnostics section intact with telemetryCollector attached");
            Check(!Contains(js, "\"jobs\":") && !Contains(js, "\"uiTheme\":") && !Contains(js, "\"vfx\":") &&
                      !Contains(js, "\"scripting\":") && !Contains(js, "\"memoryResidency\":") &&
                      !Contains(js, "\"frameTiming\":") && !Contains(js, "\"renderBatchShader\":"),
                  "C24-W3/W10/W12 unpopulated telemetry sections omitted");
        }

        // Partial update: jobs + vfx only.
        diag::JobPoolTelemetry jobs{};
        jobs.requestedPolicy = -1;
        jobs.activeWorkers = 4u;
        jobs.waves = 15u;
        jobs.claimed = UINT64_C(9007199254741001);
        jobs.returned = UINT64_C(9007199254741000);
        jobs.stolen = 19u;
        jobs.queuePeak = 24u;
        (void)telemetry.UpdateJobs(jobs);

        diag::VfxSubsystemTelemetry vfx{};
        vfx.activeInstances = 64u;
        vfx.activeGpuGroups = 5u;
        vfx.activeCpuGroups = 2u;
        vfx.droppedSpawns = 11u;
        vfx.fallbackCount = 3u;
        (void)telemetry.UpdateVfx(vfx);

        auto partialSnap = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        Check(partialSnap.IsOk(), "C24-W3 partial InspectSceneJson succeeds");
        if (partialSnap) {
            const StringView js = partialSnap.Value().View();
            Check(Contains(js, "\"jobs\":{") && Contains(js, "\"vfx\":{") &&
                      !Contains(js, "\"uiTheme\":") && !Contains(js, "\"scripting\":") &&
                      !Contains(js, "\"memoryResidency\":") && !Contains(js, "\"frameTiming\":") &&
                      !Contains(js, "\"renderBatchShader\":"),
                  "C24-W3/W10/W12 partial registration exposes only populated jobs + vfx sections");
            printf("JSON_PARTIAL %.*s\n", static_cast<int>(js.Size()), js.Data());
        }

        // Zero-alloc hot updates check before populating uiTheme + scripting + memoryResidency.
        const uint64_t allocsBefore = allocator.TotalAllocationCount();
        for (uint32_t i = 0u; i < 125u; ++i) {
            jobs.waves = 15u + i;
            (void)telemetry.UpdateJobs(jobs);
            (void)telemetry.UpdateUi(StringView("high_contrast_\"v2\"\\dark"), 10u + i, 21u, 3u, 2u);
            (void)telemetry.UpdateVfx(vfx);
            diag::ScriptHotReloadTelemetry sc{};
            sc.reloadGeneration = 7u + i;
            sc.lastReloadDurationUs = 850u;
            sc.structuredErrorCount = 1u;
            sc.activeAliasCount = 8u;
            (void)telemetry.UpdateScripting(sc);
            diag::MemoryResidencyTelemetry mem{};
            mem.totalActiveBytes = UINT64_C(9007199254742000) + i;
            mem.globalPeakBytes = UINT64_C(9007199254749000);
            mem.liveAllocCount = 4096u + i;
            mem.refusedFreeRetries = 4u;
            mem.lastTrimReclaimedBytes = 1048576u;
            mem.lastTrimSkippedPinnedPools = 2u;
            mem.sizeHistogram[0] = 64u;
            mem.sizeHistogram[1] = 256u;
            mem.sizeHistogram[2] = 1024u;
            mem.sizeHistogram[3] = 4096u;
            mem.sizeHistogram[4] = 16384u;
            mem.sizeHistogram[5] = 65536u;
            mem.sizeHistogram[6] = 262144u;
            mem.sizeHistogram[7] = 524288u;
            (void)telemetry.UpdateMemoryResidency(mem);
            diag::FrameTimingTelemetry ft{};
            ft.p50Us = 16667u;
            ft.p95Us = 18400u;
            ft.p99Us = 25100u;
            ft.maxUs = UINT64_C(9007199254743000) + i;
            ft.meanUs = 17050u;
            ft.sampleCount = 120u;
            ft.hitstopActive = (i % 2u) == 0u;
            ft.timeScaleMilli = 500u;
            (void)telemetry.UpdateFrameTiming(ft);
            diag::RenderBatchShaderTelemetry rbs{};
            rbs.totalBatches = 14u + (i % 4u);
            rbs.mergedDrawCalls = 128u;
            rbs.breaksByTexture = 6u;
            rbs.breaksByPipeline = 2u;
            rbs.breaksByBlend = 3u;
            rbs.breaksByScissorClip = 1u;
            rbs.psoCacheHits = UINT64_C(9007199254744000) + i;
            rbs.psoPrewarmHits = 48u;
            rbs.psoColdCompiles = 2u;
            rbs.psoMaxColdCompileUs = 3750u;
            (void)telemetry.UpdateRenderBatchShader(rbs);
        }
        Check(allocator.TotalAllocationCount() == allocsBefore,
              "C24-W3/W10/W12 875 hot telemetry updates perform zero heap allocations");

        auto fullSnapA = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        auto fullSnapB = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        Check(fullSnapA.IsOk() && fullSnapB.IsOk(), "C24-W3 full InspectSceneJson succeeds");
        if (fullSnapA && fullSnapB) {
            const StringView jsA = fullSnapA.Value().View();
            const StringView jsB = fullSnapB.Value().View();
            Check(jsA.Size() == jsB.Size() && memcmp(jsA.Data(), jsB.Data(), jsA.Size()) == 0,
                  "C24-W3 repeated InspectSceneJson is byte-for-byte deterministic and side-effect free");
            Check(Contains(jsA, "\"jobs\":{") && Contains(jsA, "\"requestedPolicy\":-1") &&
                      Contains(jsA, "\"claimed\":\"9007199254741001\"") &&
                      Contains(jsA, "\"uiTheme\":{") &&
                      Contains(jsA, "\"activeThemeId\":\"high_contrast_\\u0022v2\\u0022\\u005cdark\"") &&
                      Contains(jsA, "\"colorEmojiGlyphCount\":21") &&
                      Contains(jsA, "\"virtualListActiveCount\":3") &&
                      Contains(jsA, "\"activeToastCount\":2") &&
                      Contains(jsA, "\"vfx\":{") && Contains(jsA, "\"activeInstances\":64") &&
                      Contains(jsA, "\"activeGpuGroups\":5") && Contains(jsA, "\"activeCpuGroups\":2") &&
                      Contains(jsA, "\"droppedSpawns\":\"11\"") && Contains(jsA, "\"fallbackCount\":\"3\"") &&
                      Contains(jsA, "\"scripting\":{") && Contains(jsA, "\"lastReloadDurationUs\":\"850\"") &&
                      Contains(jsA, "\"structuredErrorCount\":1") && Contains(jsA, "\"activeAliasCount\":8") &&
                      Contains(jsA, "\"memoryResidency\":{") &&
                      Contains(jsA, "\"totalActiveBytes\":\"9007199254742124\"") &&
                      Contains(jsA, "\"globalPeakBytes\":\"9007199254749000\"") &&
                      Contains(jsA, "\"liveAllocCount\":\"4220\"") &&
                      Contains(jsA, "\"refusedFreeRetries\":\"4\"") &&
                      Contains(jsA, "\"lastTrimReclaimedBytes\":\"1048576\"") &&
                      Contains(jsA, "\"lastTrimSkippedPinnedPools\":2") &&
                      Contains(jsA,
                               "\"sizeHistogram\":[\"64\",\"256\",\"1024\",\"4096\",\"16384\",\"65536\",\"262144\",\"524288\"]") &&
                      Contains(jsA, "\"frameTiming\":{") && Contains(jsA, "\"p50Us\":\"16667\"") &&
                      Contains(jsA, "\"p95Us\":\"18400\"") && Contains(jsA, "\"p99Us\":\"25100\"") &&
                      Contains(jsA, "\"maxUs\":\"9007199254743124\"") && Contains(jsA, "\"meanUs\":\"17050\"") &&
                      Contains(jsA, "\"sampleCount\":120") && Contains(jsA, "\"hitstopActive\":true") &&
                      Contains(jsA, "\"timeScaleMilli\":500") &&
                      Contains(jsA, "\"renderBatchShader\":{") && Contains(jsA, "\"totalBatches\":14") &&
                      Contains(jsA, "\"mergedDrawCalls\":128") && Contains(jsA, "\"breaksByTexture\":6") &&
                      Contains(jsA, "\"breaksByPipeline\":2") && Contains(jsA, "\"breaksByBlend\":3") &&
                      Contains(jsA, "\"breaksByScissorClip\":1") &&
                      Contains(jsA, "\"psoCacheHits\":\"9007199254744124\"") &&
                      Contains(jsA, "\"psoPrewarmHits\":\"48\"") && Contains(jsA, "\"psoColdCompiles\":\"2\"") &&
                      Contains(jsA, "\"psoMaxColdCompileUs\":\"3750\""),
                  "C24-W3/W10/W12 full InspectSceneJson emits all 7 subsystem sections accurately");
            printf("JSON_FULL %.*s\n", static_cast<int>(jsA.Size()), jsA.Data());
        }

        // Dynamic detach via SetTelemetryCollector(nullptr) restores clean baseline without reopening.
        probe.SetTelemetryCollector(nullptr);
        auto detachedSnap = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        Check(detachedSnap.IsOk(), "C24-W3 InspectSceneJson after SetTelemetryCollector(nullptr) succeeds");
        if (detachedSnap) {
            const StringView js = detachedSnap.Value().View();
            Check(!Contains(js, "\"jobs\":") && !Contains(js, "\"uiTheme\":") && !Contains(js, "\"vfx\":") &&
                      !Contains(js, "\"scripting\":") && !Contains(js, "\"memoryResidency\":") &&
                      !Contains(js, "\"frameTiming\":") && !Contains(js, "\"renderBatchShader\":"),
                  "C24-W3/W10/W12 detached collector omits all 7 optional telemetry sections");
        }

        // Dynamic re-attach via SetTelemetryCollector(&telemetry).
        probe.SetTelemetryCollector(&telemetry);
        auto reattachedSnap = probe.InspectSceneJson(Request{session.sessionId, session.worldEpoch, ++reqId});
        Check(reattachedSnap.IsOk() && fullSnapA.IsOk() &&
                  reattachedSnap.Value().View().Size() == fullSnapA.Value().View().Size() &&
                  memcmp(reattachedSnap.Value().View().Data(), fullSnapA.Value().View().Data(),
                         fullSnapA.Value().View().Size()) == 0,
              "C24-W3 re-attached collector restores byte-identical InspectSceneJson");

        Check(probe.Close().IsOk(), "C24-W3 close telemetry-wired probe");
    }

    // 3. Cross-instance determinism: two independent LocalProbe + TelemetryCollector pairs produce
    //    byte-for-byte identical InspectSceneJson output.
    {
        auto runMirror = [&](String& outJson) -> bool {
            diag::TelemetryCollector mirrorTelemetry;
            diag::JobPoolTelemetry j{0, 0u, 3u, 12u, 12u, 0u, 4u};
            diag::VfxSubsystemTelemetry v{8u, 1u, 1u, 0u, 0u};
            diag::ScriptHotReloadTelemetry sc{2u, 125u, 0u, 3u};
            diag::MemoryResidencyTelemetry mem{4096u, 8192u, 10u, 1u, 2048u, 1u, {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 0u}};
            diag::FrameTimingTelemetry ft{16600u, 17500u, 19000u, 21000u, 16800u, 60u, false, 1000u};
            diag::RenderBatchShaderTelemetry rbs{6u, 32u, 2u, 1u, 1u, 0u, 100u, 20u, 0u, 0u};
            (void)mirrorTelemetry.UpdateJobs(j);
            (void)mirrorTelemetry.UpdateUi("default_light", 1u, 0u, 1u, 0u);
            (void)mirrorTelemetry.UpdateVfx(v);
            (void)mirrorTelemetry.UpdateScripting(sc);
            (void)mirrorTelemetry.UpdateMemoryResidency(mem);
            (void)mirrorTelemetry.UpdateFrameTiming(ft);
            (void)mirrorTelemetry.UpdateRenderBatchShader(rbs);

            LocalProbe p;
            Config cfg{};
            cfg.sessionId = UINT64_C(0xC240000000000099);
            cfg.bundleDigest = UINT64_C(0x55AA55AA55AA55AA);
            cfg.profile = BuildProfile::Development;
            cfg.protocolVersion = 1u;
            cfg.permissions = kAll;
            cfg.local = true;
            cfg.buildId = StringView("nova-w3-det");
            cfg.diagnostics.telemetryCollector = &mirrorTelemetry;
            auto opened = p.Open(allocator.Context(), cfg, 9001u);
            if (!opened) {
                return false;
            }
            const Session s = opened.Value();
            auto snap = p.InspectSceneJson(Request{s.sessionId, s.worldEpoch, 1u});
            (void)p.Close();
            if (!snap) {
                return false;
            }
            outJson = std::move(snap.Value());
            return true;
        };

        String detA(allocator.Context());
        String detB(allocator.Context());
        Check(runMirror(detA) && runMirror(detB) && detA.Size() == detB.Size() &&
                  memcmp(detA.Data(), detB.Data(), detA.Size()) == 0,
              "C24-W3 two independent LocalProbe+TelemetryCollector instances yield byte-identical JSON");
    }

    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes() + allocator.InvalidDeallocationCount() +
                           allocator.CrossContextDeallocationCount();
    Check(leaks == 0u, "C24-W3 zero allocator leaks");

    printf("NOVA_AI_PROBE_TELEMETRY_TESTS checks=%d failures=%d leaks=%llu\n", g_checks, g_failures,
           static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}
