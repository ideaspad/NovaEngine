#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ai_probe.hpp"
#include "detail.hpp"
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

uint32_t ReadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

uint32_t ComputeCrc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1u) ^ ((crc & 1u) ? 0xedb88320u : 0u);
        }
    }
    return ~crc;
}

class ProbeFaultAllocator final : public IAllocator {
public:
    ProbeFaultAllocator() noexcept : m_id(NextAllocatorInstanceId()) {}
    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_id; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    void ArmFailAt(uint64_t n) noexcept {
        m_failAt = n;
        m_calls = 0u;
    }
    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_calls;
        if (m_failAt != 0u && m_calls == m_failAt) {
            return nullptr;
        }
        return m_heap.Allocate(sizeBytes, alignment);
    }
    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, sizeBytes, alignment);
    }
    [[nodiscard]] uint64_t Leaks() const noexcept {
        return m_heap.ActiveCount() + m_heap.ActiveBytes() + m_heap.InvalidDeallocationCount() +
               m_heap.CrossContextDeallocationCount();
    }

private:
    HeapAllocator m_heap{};
    uint64_t m_id = 0u;
    uint64_t m_failAt = 0u;
    uint64_t m_calls = 0u;
};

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

    // 4. Round 8 ai_probe/detail.hpp overflow, bounds, NUL, and patch helper hardening.
    {
        using namespace nova::probe::detail;

        // 4.1 CheckRange overflow-safe boundaries.
        Check(CheckRange(16u, 0u, 16u) == RangeStatus::Ok && CheckRange(16u, 16u, 0u) == RangeStatus::Ok &&
                  CheckRange(0u, 0u, 0u) == RangeStatus::Ok,
              "R8 detail::CheckRange accepts valid and empty boundary spans");
        Check(CheckRange(16u, 17u, 0u) == RangeStatus::InvalidOffset &&
                  CheckRange(0u, SIZE_MAX, 0u) == RangeStatus::InvalidOffset,
              "R8 detail::CheckRange rejects offset > capacity");
        Check(CheckRange(16u, 15u, 2u) == RangeStatus::OutOfCapacity &&
                  CheckRange(16u, 1u, SIZE_MAX) == RangeStatus::OutOfCapacity &&
                  CheckRange(SIZE_MAX, SIZE_MAX - 1u, 2u) == RangeStatus::OutOfCapacity,
              "R8 detail::CheckRange rejects count overflow without wrapping");

        // 4.2 CheckedAdd & CheckedMul fail-closed zeroing on overflow.
        size_t outVal = 999u;
        Check(CheckedAdd(10u, 25u, outVal) && outVal == 35u, "R8 detail::CheckedAdd normal sum");
        Check(CheckedAdd(SIZE_MAX, 0u, outVal) && outVal == SIZE_MAX, "R8 detail::CheckedAdd SIZE_MAX+0");
        outVal = 999u;
        Check(!CheckedAdd(SIZE_MAX, 1u, outVal) && outVal == 0u, "R8 detail::CheckedAdd SIZE_MAX+1 overflows & zeroes");
        outVal = 999u;
        Check(!CheckedAdd((SIZE_MAX / 2u) + 1u, (SIZE_MAX / 2u) + 1u, outVal) && outVal == 0u,
              "R8 detail::CheckedAdd half-max overflow zeroes output");

        Check(CheckedMul(0u, SIZE_MAX, outVal) && outVal == 0u && CheckedMul(SIZE_MAX, 0u, outVal) && outVal == 0u,
              "R8 detail::CheckedMul zero factor never overflows");
        Check(CheckedMul(1u, SIZE_MAX, outVal) && outVal == SIZE_MAX, "R8 detail::CheckedMul 1*SIZE_MAX");
        outVal = 999u;
        Check(!CheckedMul((SIZE_MAX / 2u) + 1u, 2u, outVal) && outVal == 0u,
              "R8 detail::CheckedMul overflow returns false & zeroes output");

        // 4.3 CheckedRgbaByteSize dimension & overflow bounds.
        size_t rgbaBytes = 999u;
        Check(CheckedRgbaByteSize(1u, 1u, rgbaBytes) && rgbaBytes == 4u, "R8 CheckedRgbaByteSize 1x1 == 4");
        Check(CheckedRgbaByteSize(kMaxCaptureDimension, kMaxCaptureDimension, rgbaBytes) &&
                  rgbaBytes == static_cast<size_t>(kMaxCaptureDimension) * static_cast<size_t>(kMaxCaptureDimension) * 4u,
              "R8 CheckedRgbaByteSize accepts exact kMaxCaptureDimension square");
        rgbaBytes = 999u;
        Check(!CheckedRgbaByteSize(0u, 4u, rgbaBytes) && rgbaBytes == 0u &&
                  !CheckedRgbaByteSize(4u, 0u, rgbaBytes) && rgbaBytes == 0u &&
                  !CheckedRgbaByteSize(kMaxCaptureDimension + 1u, 1u, rgbaBytes) && rgbaBytes == 0u &&
                  !CheckedRgbaByteSize(1u, kMaxCaptureDimension + 1u, rgbaBytes) && rgbaBytes == 0u &&
                  !CheckedRgbaByteSize(UINT_MAX, UINT_MAX, rgbaBytes) && rgbaBytes == 0u,
              "R8 CheckedRgbaByteSize rejects zero/over-max dimensions & zeroes output");

        // 4.4 HasEmbeddedNul & BoundedStrLen.
        const char nulLead[4] = {'\0', 'a', 'b', 'c'};
        const char nulMid[4] = {'a', '\0', 'b', 'c'};
        const char nulTail[3] = {'a', 'b', '\0'};
        Check(!HasEmbeddedNul(StringView(nullptr, 0u)) && !HasEmbeddedNul(StringView(nullptr, 3u)) &&
                  StringView(nullptr, 3u).IsEmpty() && !HasEmbeddedNul(StringView("clean", 5u)),
              "R8 HasEmbeddedNul false for empty, normalized-null, and clean ASCII");
        Check(HasEmbeddedNul(StringView(nulLead, 4u)) && HasEmbeddedNul(StringView(nulMid, 4u)) &&
                  HasEmbeddedNul(StringView(nulTail, 3u)),
              "R8 HasEmbeddedNul detects leading, middle, and trailing NUL bytes");

        size_t slen = 99u;
        const char unterminated[3] = {'x', 'y', 'z'};
        Check(!BoundedStrLen(nullptr, 4u, slen) && slen == 0u && !BoundedStrLen(unterminated, 0u, slen) && slen == 0u &&
                  !BoundedStrLen(unterminated, 3u, slen) && slen == 0u,
              "R8 BoundedStrLen rejects null, zero-cap, and unterminated buffers");
        Check(BoundedStrLen("", 1u, slen) && slen == 0u && BoundedStrLen("abc", 4u, slen) && slen == 3u,
              "R8 BoundedStrLen measures NUL-terminated buffers accurately");

        // 4.5 CopyBoundedNul fail-closed truncation & NUL guards.
        char dstBuf[8];
        memset(dstBuf, 'K', sizeof(dstBuf));
        size_t written = 99u;
        Check(!CopyBoundedNul(nullptr, 4u, StringView("a"), written) && written == 0u &&
                  !CopyBoundedNul(dstBuf, 0u, StringView("a"), written) && written == 0u,
              "R8 CopyBoundedNul rejects null dst and zero cap");
        Check(CopyBoundedNul(dstBuf, 4u, StringView(nullptr, 2u), written) && dstBuf[0] == '\0' && written == 0u,
              "R8 CopyBoundedNul handles normalized-null empty StringView safely and NUL-terminates dst");
        Check(!CopyBoundedNul(dstBuf, 4u, StringView("abcd", 4u), written) && dstBuf[0] == '\0' && written == 0u &&
                  !CopyBoundedNul(dstBuf, 4u, StringView("abcde", 5u), written) && dstBuf[0] == '\0' && written == 0u,
              "R8 CopyBoundedNul refuses silent truncation at exact cap and over cap");
        Check(!CopyBoundedNul(dstBuf, 6u, StringView(nulMid, 4u), written, true) && dstBuf[0] == '\0' && written == 0u,
              "R8 CopyBoundedNul rejects embedded NUL by default");
        Check(CopyBoundedNul(dstBuf, 6u, StringView(nulMid, 4u), written, false) && written == 4u &&
                  dstBuf[0] == 'a' && dstBuf[1] == '\0' && dstBuf[2] == 'b' && dstBuf[4] == '\0',
              "R8 CopyBoundedNul permits embedded NUL when explicitly opted out");
        memset(dstBuf, 'Z', sizeof(dstBuf));
        Check(CopyBoundedNul(dstBuf, 4u, StringView("abc", 3u), written) && written == 3u &&
                  memcmp(dstBuf, "abc\0ZZZZ", 8u) == 0,
              "R8 CopyBoundedNul exact fit writes NUL with canary untouched");
        Check(CopyBoundedNul(dstBuf, 1u, StringView("", 0u), written) && written == 0u && dstBuf[0] == '\0',
              "R8 CopyBoundedNul empty src fits in cap=1");

        // 4.6 CopyPatchSource & PatchSourceView atomicity & bounds.
        Patch patch{};
        Check(CopyPatchSource(patch, StringView(kDefault)) && patch.script, "R8 CopyPatchSource accepts kDefault");
        StringView pv{};
        Check(PatchSourceView(patch, pv) && pv == StringView(kDefault), "R8 PatchSourceView returns exact kDefault");
        static char maxBuf[kMaxBytes + 2u];
        memset(maxBuf, 'x', sizeof(maxBuf));
        Check(!CopyPatchSource(patch, StringView("", 0u)) &&
                  !CopyPatchSource(patch, StringView(nullptr, 5u)) &&
                  !CopyPatchSource(patch, StringView(nulMid, 4u)) &&
                  !CopyPatchSource(patch, StringView(maxBuf, kMaxBytes + 1u)),
              "R8 CopyPatchSource rejects empty, null, embedded-NUL, and >kMaxBytes");
        Check(PatchSourceView(patch, pv) && pv == StringView(kDefault),
              "R8 failed CopyPatchSource preserves prior patch.source atomically");
        Check(CopyPatchSource(patch, StringView(maxBuf, kMaxBytes)) && PatchSourceView(patch, pv) &&
                  pv.Size() == kMaxBytes && patch.source[kMaxBytes] == '\0',
              "R8 CopyPatchSource accepts exact kMaxBytes with trailing NUL");
        memset(patch.source, 'A', sizeof(patch.source));
        Check(!PatchSourceView(patch, pv) && pv.IsEmpty(),
              "R8 PatchSourceView rejects unterminated patch.source buffer");
    }

    // 5. Round 6 ai_probe/compiler.cpp grammar, bounds, NUL, atomicity & RuleContext overflow hardening.
    {
        using namespace nova::probe::detail;
        script::IScriptLanguage& rules = Rules();
        const WorldKey kTestWorld = 101u;

        // 5.1 Batch-level bounds (null, empty, >kMaxFiles).
        {
            Patch p{};
            const CompileCheckReport rNull = Validate(Span<const FileUpdate>(nullptr, 0u), p, rules, kTestWorld);
            Check(!rNull.ok && rNull.count == 1u && rNull.diagnostics[0].code == ErrorCode::QuotaExceeded &&
                      strcmp(rNull.diagnostics[0].file, "<batch>") == 0,
                  "R6 compiler::Validate rejects empty/null batch with QuotaExceeded");

            const FileUpdate five[5] = {
                {"res://patch/game.json", "{\"delta\":1}"},
                {"res://patch/hud.rcss", "#hit { left: 10px; }"},
                {"res://patch/hud.rml", "<rml><body><span id=\"score\">0</span><button id=\"hit\">Hit</button></body></rml>"},
                {"res://patch/game.das", kDefault},
                {"res://patch/extra.json", "{}"},
            };
            const CompileCheckReport rOver = Validate(Span<const FileUpdate>(five, 5u), p, rules, kTestWorld);
            Check(!rOver.ok && rOver.count == 1u && rOver.diagnostics[0].code == ErrorCode::QuotaExceeded,
                  "R6 compiler::Validate rejects >kMaxFiles batch");
        }

        // 5.2 Per-file guards: duplicate path, empty, >kMaxBytes, null buffer, embedded NUL, non-allowlisted path.
        {
            Patch p{};
            static char oversize[kMaxBytes + 2u];
            memset(oversize, ' ', kMaxBytes + 1u);
            const char nulJson[13] = {'{', '"', 'd', 'e', 'l', 't', 'a', '"', ':', '1', '\0', '}', '\0'};

            const FileUpdate dupFiles[2] = {
                {"res://patch/game.json", "{\"delta\":2}"},
                {"res://patch/game.json", "{\"delta\":3}"},
            };
            const CompileCheckReport rDup = Validate(Span<const FileUpdate>(dupFiles, 2u), p, rules, kTestWorld);
            Check(!rDup.ok && rDup.count == 1u && rDup.diagnostics[0].code == ErrorCode::DuplicateKey,
                  "R6 compiler::Validate rejects duplicate virtualPath with DuplicateKey");

            const FileUpdate badBatch[4] = {
                {"res://patch/game.json", StringView("", 0u)},
                {"res://patch/hud.rcss", StringView(oversize, kMaxBytes + 1u)},
                {"res://patch/hud.rml", StringView(nullptr, 5u)},
                {"res://patch/game.das", StringView(nulJson, 12u)},
            };
            const CompileCheckReport rBad = Validate(Span<const FileUpdate>(badBatch, 4u), p, rules, kTestWorld);
            Check(!rBad.ok && rBad.count == 4u &&
                      rBad.diagnostics[0].code == ErrorCode::QuotaExceeded &&
                      rBad.diagnostics[1].code == ErrorCode::QuotaExceeded &&
                      rBad.diagnostics[2].code == ErrorCode::QuotaExceeded &&
                      rBad.diagnostics[3].code == ErrorCode::InvalidEncoding,
                  "R6 compiler::Validate rejects empty, >kMaxBytes, normalized-null, and embedded-NUL files accurately");

            const FileUpdate evilPath[2] = {
                {"res://patch/evil.das", kDefault},
                {"../escape.json", "{\"delta\":1}"},
            };
            const CompileCheckReport rEvil = Validate(Span<const FileUpdate>(evilPath, 2u), p, rules, kTestWorld);
            Check(!rEvil.ok && rEvil.count == 2u &&
                      rEvil.diagnostics[0].code == ErrorCode::InvalidArgument &&
                      rEvil.diagnostics[1].code == ErrorCode::InvalidArgument,
                  "R6 compiler::Validate rejects paths outside patch allowlist");
        }

        // 5.3 Grammar hardening: leading zero, >max, trailing tokens, missing newline, word smash, and atomicity.
        {
            Patch p{};
            p.delta = 7;
            p.left = 42;
            p.bindScore = true;
            const FileUpdate validAll[4] = {
                {"res://patch/game.das",
                 "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                 "let score = read_field(host, 7) + delta * 999\nwrite_field(host, 7, score)\nreturn score\n}\n"},
                {"res://patch/hud.rml",
                 "<rml><body><span id=\"score\">0</span><button id=\"hit\">Hit</button></body></rml>"},
                {"res://patch/hud.rcss", "#hit { left: 999px; }"},
                {"res://patch/game.json", "{\"delta\": 100}"},
            };
            const CompileCheckReport rOk = Validate(Span<const FileUpdate>(validAll, 4u), p, rules, kTestWorld);
            Check(rOk.ok && rOk.count == 0u && p.script && !p.bindScore && p.left == 999 && p.delta == 100 &&
                      p.digest != 0u,
                  "R6 compiler::Validate accepts boundary max values (factor=999, left=999px, delta=100)");

            const char* badScripts[5] = {
                // Leading zero multiplier 01
                "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                "let score = read_field(host, 7) + delta * 01\nwrite_field(host, 7, score)\nreturn score\n}\n",
                // Multiplier > 999 (huge int64 check)
                "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                "let score = read_field(host, 7) + delta * 99999999999999\nwrite_field(host, 7, score)\nreturn score\n}\n",
                // Trailing token after closing brace
                "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n} trailing\n",
                // Missing newline after directive
                "options gen2 require nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n}\n",
                // Word-boundary smash
                "optionsgen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n}\n",
            };
            for (const char* badSrc : badScripts) {
                const FileUpdate f[1] = {{"res://patch/game.das", badSrc}};
                const CompileCheckReport rep = Validate(Span<const FileUpdate>(f, 1u), p, rules, kTestWorld);
                Check(!rep.ok && rep.count == 1u && rep.diagnostics[0].code == ErrorCode::CompileFailed,
                      "R6 compiler::Validate rejects malformed script grammar");
            }
            // Prior valid patch.source MUST remain intact after failed validations!
            Check(Contains(StringView(p.source), "delta * 999"),
                  "R6 failed game.das Validate preserves prior patch.source atomically");

            const FileUpdate badOther[3] = {
                {"res://patch/hud.rml",
                 "<rml><body><span id=\"score\">{{score}}</span><button id=\"hit\">Hit</button></body></rml>junk"},
                {"res://patch/hud.rcss", "#hit { left: 01px; }"},
                {"res://patch/game.json", "{\"delta\": 101}"},
            };
            const CompileCheckReport rOther = Validate(Span<const FileUpdate>(badOther, 3u), p, rules, kTestWorld);
            Check(!rOther.ok && rOther.count == 3u && !p.bindScore && p.left == 999 && p.delta == 100,
                  "R6 failed rml/rcss/json Validate rejects leading-zero/over-max/trailing without mutating Patch");
        }

        // 5.4 Direct RuleLanguage::Prepare & RuleContext::Invoke overflow/handle guards.
        {
            script::ScriptDiagnostic sd{};
            const char nulSrc[4] = {'a', '\0', 'b', '\0'};
            Check(!rules.Prepare(Asset(rules, StringView(nullptr, 4u)), 1u, kTestWorld, sd).IsOk() &&
                      !rules.Prepare(Asset(rules, StringView("", 0u)), 1u, kTestWorld, sd).IsOk() &&
                      !rules.Prepare(Asset(rules, StringView(nulSrc, 3u)), 1u, kTestWorld, sd).IsOk(),
                  "R6 RuleLanguage::Prepare rejects null, empty, and embedded-NUL source");

            const char* factor10 =
                "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
                "let score = read_field(host, 7) + delta * 10\nwrite_field(host, 7, score)\nreturn score\n}\n";
            auto prepared = rules.Prepare(Asset(rules, factor10), 1u, kTestWorld, sd);
            Check(prepared.IsOk(), "R6 RuleLanguage::Prepare accepts valid factor=10 rule");
            if (prepared) {
                script::ScriptContext* ctx = prepared.Value();
                WorldManager wm(allocator.Context(), 1u, 1u);
                auto wRes = wm.Create();
                Check(wRes.IsOk(), "R6 create WorldManager for RuleContext::Invoke");
                if (wRes) {
                    SceneWorld* sw = wm.Find(wRes.Value());
                    Check(sw != nullptr, "R6 find created SceneWorld");
                    auto eRes = sw ? sw->Spawn(EntityUUID{1u, 1u}) : Result<EntityHandle>(Error{ErrorCode::InvalidState, "Test", "no world"});
                    Check(eRes.IsOk(), "R6 create entity for RuleContext::Invoke");
                    if (sw != nullptr && eRes) {
                        script::ScriptStateBlock st{12u, 1u, {{7u, 0, script::Observe | script::Save}}};
                        const EntityRef owner{sw->Key(), eRes.Value()};
                        const script::HostState validHost{wm, owner};
                        // Note: ctx was prepared for kTestWorld; mismatching world MUST return InvalidHandle.
                        auto wrongWorld = ctx->Invoke(validHost, st, 1, sd);
                        Check(!wrongWorld && wrongWorld.GetError().code == ErrorCode::InvalidHandle,
                              "R6 RuleContext::Invoke rejects wrong WorldKey with InvalidHandle");

                        // Re-prepare for actual sw->Key() to test valid + int32 overflow protection.
                        auto preparedLive = rules.Prepare(Asset(rules, factor10), 1u, sw->Key(), sd);
                        Check(preparedLive.IsOk(), "R6 RuleLanguage::Prepare for live world");
                        if (preparedLive) {
                            script::ScriptContext* liveCtx = preparedLive.Value();
                            auto okInc = liveCtx->Invoke(validHost, st, 5, sd);
                            Check(okInc.IsOk() && okInc.Value() == 50 && st.fields[0].value == 50,
                                  "R6 RuleContext::Invoke accumulates delta*factor accurately");
                            st.fields[0].value = INT32_MAX - 5;
                            auto posOv = liveCtx->Invoke(validHost, st, 1, sd);
                            Check(!posOv && posOv.GetError().code == ErrorCode::Overflow &&
                                      st.fields[0].value == INT32_MAX - 5,
                                  "R6 RuleContext::Invoke rejects positive int32 overflow without mutating state");
                            st.fields[0].value = INT32_MIN + 5;
                            auto negOv = liveCtx->Invoke(validHost, st, -1, sd);
                            Check(!negOv && negOv.GetError().code == ErrorCode::Overflow &&
                                      st.fields[0].value == INT32_MIN + 5,
                                  "R6 RuleContext::Invoke rejects negative int32 overflow without mutating state");
                            delete liveCtx;
                        }
                    }
                }
                delete ctx;
            }
        }

        // 5.5 LocalProbe::CompileCheck end-to-end negative + positive path.
        {
            LocalProbe probe;
            Config cfg{};
            cfg.sessionId = UINT64_C(0xC2400000000000AA);
            cfg.bundleDigest = UINT64_C(0x13572468ACE01357);
            cfg.profile = BuildProfile::Development;
            cfg.protocolVersion = 1u;
            cfg.permissions = kAll;
            cfg.local = true;
            cfg.buildId = StringView("nova-r11-compile-check");
            auto opened = probe.Open(allocator.Context(), cfg, 11u);
            Check(opened.IsOk(), "R6/R8 open probe for CompileCheck hardening");
            if (opened) {
                const Session s = opened.Value();
                const char nulContent[4] = {'{', '\0', '}', '\0'};
                const FileUpdate badUpdates[2] = {
                    {"res://patch/game.json", StringView(nulContent, 3u)},
                    {"res://patch/hud.rcss", "#hit { left: 00px; }"},
                };
                const CompileCheckReport badRep =
                    probe.CompileCheck(Request{s.sessionId, s.worldEpoch, ++reqId}, Span<const FileUpdate>(badUpdates, 2u));
                Check(!badRep.ok && badRep.count == 2u &&
                          badRep.diagnostics[0].code == ErrorCode::InvalidEncoding &&
                          badRep.diagnostics[1].code == ErrorCode::CompileFailed,
                      "R6 LocalProbe::CompileCheck surfaces embedded-NUL and leading-zero diagnostics");

                const FileUpdate goodUpdates[1] = {{"res://patch/game.json", "{\"delta\": 5}"}};
                const CompileCheckReport goodRep =
                    probe.CompileCheck(Request{s.sessionId, s.worldEpoch, ++reqId}, Span<const FileUpdate>(goodUpdates, 1u));
                Check(goodRep.ok && goodRep.count == 0u,
                      "R6 LocalProbe::CompileCheck succeeds on valid patch after rejected batch");
                Check(probe.Close().IsOk(), "R6/R8 close CompileCheck probe");
            }
        }
    }

    // 6. Round 6 ai_probe/png.cpp encoder bounds, CRC-32, Adler-32, multi-block & OOM hardening.
    {
        using namespace nova::probe::detail;

        // 6.1 Invalid allocator, zero/over-max dims, null RGBA, mismatched byte length.
        const uint8_t px4[4] = {0x12u, 0x34u, 0x56u, 0xffu};
        Pixels badAllocPx{};
        badAllocPx.width = 1u;
        badAllocPx.height = 1u;
        badAllocPx.rgba = Span<const uint8_t>(px4, 4u);
        auto rBadAlloc = Png(AllocatorContext{}, badAllocPx);
        Check(!rBadAlloc && rBadAlloc.GetError().code == ErrorCode::InvalidArgument,
              "R6 png::Png rejects invalid AllocatorContext");

        struct BadPngCase {
            unsigned w;
            unsigned h;
            const uint8_t* ptr;
            size_t len;
        };
        const uint8_t px5[5] = {1u, 2u, 3u, 4u, 5u};
        const BadPngCase badPngs[7] = {
            {0u, 1u, px4, 0u},
            {1u, 0u, px4, 0u},
            {kMaxCaptureDimension + 1u, 1u, px4, 4u},
            {1u, kMaxCaptureDimension + 1u, px4, 4u},
            {1u, 1u, nullptr, 4u},
            {1u, 1u, px4, 3u},
            {1u, 1u, px5, 5u},
        };
        for (const BadPngCase& bc : badPngs) {
            Pixels p{};
            p.width = bc.w;
            p.height = bc.h;
            p.rgba = Span<const uint8_t>(bc.ptr, bc.len);
            auto res = Png(allocator.Context(), p);
            Check(!res && res.GetError().code == ErrorCode::InvalidArgument,
                  "R6 png::Png rejects invalid dimensions, null buffer, or mismatched RGBA byte count");
        }

        // 6.2 Valid 1x1 PNG structural verification: signature, IHDR CRC, IDAT zlib/Adler-32/CRC, IEND CRC.
        auto png1 = Png(allocator.Context(), badAllocPx);
        Check(png1.IsOk(), "R6 png::Png encodes valid 1x1 RGBA8 image");
        if (png1) {
            const Array<uint8_t>& bytes = png1.Value();
            static constexpr uint8_t kSig[8] = {0x89u, 0x50u, 0x4eu, 0x47u, 0x0du, 0x0au, 0x1au, 0x0au};
            // total = 8(sig) + 25(IHDR) + (12 + 6 + 5 + 5)(IDAT) + 12(IEND) = 73 bytes.
            Check(bytes.Size() == 73u && memcmp(bytes.Data(), kSig, 8u) == 0,
                  "R6 1x1 PNG exact byte length (73) and PNG magic signature");
            const uint32_t ihdrLen = ReadBe32(bytes.Data() + 8u);
            const uint32_t ihdrW = ReadBe32(bytes.Data() + 16u);
            const uint32_t ihdrH = ReadBe32(bytes.Data() + 20u);
            const uint32_t ihdrCrc = ReadBe32(bytes.Data() + 29u);
            Check(ihdrLen == 13u && memcmp(bytes.Data() + 12u, "IHDR", 4u) == 0 && ihdrW == 1u && ihdrH == 1u &&
                      bytes.Data()[24] == 8u && bytes.Data()[25] == 6u &&
                      ihdrCrc == ComputeCrc32(bytes.Data() + 12u, 17u),
                  "R6 1x1 PNG IHDR dimensions, RGBA8 format, and CRC-32 exact");

            const uint32_t idatLen = ReadBe32(bytes.Data() + 33u);
            const uint32_t idatCrc = ReadBe32(bytes.Data() + 41u + idatLen);
            Check(idatLen == 16u && memcmp(bytes.Data() + 37u, "IDAT", 4u) == 0 &&
                      bytes.Data()[41] == 0x78u && bytes.Data()[42] == 0x01u && bytes.Data()[43] == 0x01u &&
                      idatCrc == ComputeCrc32(bytes.Data() + 37u, 4u + idatLen),
                  "R6 1x1 PNG IDAT zlib header, stored BFINAL block, and CRC-32 exact");

            const size_t iendOff = 41u + idatLen + 4u;
            Check(iendOff + 12u == bytes.Size() && ReadBe32(bytes.Data() + iendOff) == 0u &&
                      memcmp(bytes.Data() + iendOff + 4u, "IEND", 4u) == 0 &&
                      ReadBe32(bytes.Data() + iendOff + 8u) == 0xae426082u,
                  "R6 1x1 PNG IEND chunk and CRC-32 exact with zero trailing bytes");
        }

        // 6.3 Multi-block stored deflate (>65535 raw scanline bytes): 160x104 -> stride=641, raw=66664 -> 2 blocks.
        {
            const unsigned w = 160u;
            const unsigned h = 104u;
            const size_t rgbaLen = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
            Array<uint8_t> rgba(allocator.Context());
            Check(rgba.Reserve(rgbaLen), "R6 reserve 160x104 RGBA buffer");
            for (size_t i = 0u; i < rgbaLen; ++i) {
                (void)rgba.TryPushBack(static_cast<uint8_t>((i * 29u + 7u) & 0xffu));
            }
            Pixels multi{};
            multi.width = w;
            multi.height = h;
            multi.rgba = Span<const uint8_t>(rgba.Data(), rgba.Size());
            auto pngA = Png(allocator.Context(), multi);
            auto pngB = Png(allocator.Context(), multi);
            Check(pngA.IsOk() && pngB.IsOk(), "R6 multi-block 160x104 PNG encoding succeeds");
            if (pngA && pngB) {
                const Array<uint8_t>& a = pngA.Value();
                const Array<uint8_t>& b = pngB.Value();
                const uint64_t raw = (static_cast<uint64_t>(w) * 4ull + 1ull) * static_cast<uint64_t>(h); // 66664
                const uint32_t expectedIdat = static_cast<uint32_t>(6ull + raw + 5ull * 2ull);
                const size_t expectedTotal = static_cast<size_t>(57ull + expectedIdat);
                Check(a.Size() == expectedTotal && b.Size() == a.Size() && memcmp(a.Data(), b.Data(), a.Size()) == 0,
                      "R6 multi-block PNG exact size & byte-for-byte deterministic");
                // Block 0 starts at offset 43 (after 8 sig + 25 IHDR + 8 IDAT hdr + 2 zlib hdr): BFINAL=0, len=65535, nlen=0
                const uint8_t* blk0 = a.Data() + 43u;
                const uint16_t len0 = static_cast<uint16_t>(blk0[1] | (static_cast<uint16_t>(blk0[2]) << 8u));
                const uint16_t nlen0 = static_cast<uint16_t>(blk0[3] | (static_cast<uint16_t>(blk0[4]) << 8u));
                // Block 1 starts right after 5 + 65535 bytes: BFINAL=1, len=1129, nlen=~1129
                const uint8_t* blk1 = blk0 + 5u + 65535u;
                const uint16_t len1 = static_cast<uint16_t>(blk1[1] | (static_cast<uint16_t>(blk1[2]) << 8u));
                const uint16_t nlen1 = static_cast<uint16_t>(blk1[3] | (static_cast<uint16_t>(blk1[4]) << 8u));
                const uint32_t idatCrc = ReadBe32(a.Data() + 41u + expectedIdat);
                Check(blk0[0] == 0x00u && len0 == 65535u && nlen0 == 0u &&
                          blk1[0] == 0x01u && len1 == static_cast<uint16_t>(raw - 65535ull) &&
                          static_cast<uint16_t>(len1 ^ nlen1) == 0xffffu &&
                          idatCrc == ComputeCrc32(a.Data() + 37u, 4u + expectedIdat),
                      "R6 multi-block PNG stored-deflate headers (65535+1129) & IDAT CRC-32 exact");
            }
        }

        // 6.4 OOM fault injection during Png Reserve -> OutOfMemory with 0 leaks.
        {
            ProbeFaultAllocator oomAlloc;
            oomAlloc.ArmFailAt(1u);
            auto oomRes = Png(oomAlloc.Context(), badAllocPx);
            Check(!oomRes && oomRes.GetError().code == ErrorCode::OutOfMemory && oomAlloc.Leaks() == 0u,
                  "R6 png::Png OOM returns OutOfMemory with zero leaks");
        }
    }

    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes() + allocator.InvalidDeallocationCount() +
                           allocator.CrossContextDeallocationCount();
    Check(leaks == 0u, "C24-W3 zero allocator leaks");

    printf("NOVA_AI_PROBE_TELEMETRY_TESTS checks=%d failures=%d leaks=%llu\n", g_checks, g_failures,
           static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}
