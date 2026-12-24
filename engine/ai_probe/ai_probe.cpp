#include "detail.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include <diagnostics.hpp>
#include <input_router.hpp>
#include <tick/timeline.hpp>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace nova::probe {
using detail::Fail;
namespace {
struct Guard {
    bool& busy;
    explicit Guard(bool& value) : busy(value) {
        busy = true;
    }
    ~Guard() {
        busy = false;
    }
};
void CopyBoundedText(char* dst, size_t dstCap, StringView src) noexcept {
    if (!dst || !dstCap) {
        return;
    }
    size_t n = 0;
    if (src.Data() != nullptr && src.Size() > 0) {
        n = src.Size() < (dstCap - 1) ? src.Size() : (dstCap - 1);
        memcpy(dst, src.Data(), n);
    }
    dst[n] = '\0';
}
bool CopyFrozenLayout(AllocatorContext alloc, const Layout& l, FrozenLayout& out) noexcept {
    out = FrozenLayout{};
    out.valid = true;
    out.width = l.width;
    out.height = l.height;
    out.metricsRevision = l.metricsRevision;
    out.layoutRevision = l.layoutRevision;
    if (l.elements.Size() == 0) {
        return true;
    }
    Array<FrozenElement> copied(alloc);
    if (!copied.Reserve(l.elements.Size())) {
        out = FrozenLayout{};
        return false;
    }
    for (size_t i = 0; i < l.elements.Size(); ++i) {
        const Element& src = l.elements[i];
        FrozenElement dst{};
        CopyBoundedText(dst.id, sizeof(dst.id), src.id);
        CopyBoundedText(dst.tag, sizeof(dst.tag), src.tag);
        CopyBoundedText(dst.text, sizeof(dst.text), src.text);
        dst.x = src.x;
        dst.y = src.y;
        dst.w = src.w;
        dst.h = src.h;
        dst.visible = src.visible;
        dst.clickable = src.clickable;
        if (!copied.TryPushBack(dst)) {
            out = FrozenLayout{};
            return false;
        }
    }
    out.elements = std::move(copied);
    return true;
}
struct Json {
    String out;
    bool ok = true;
    void Add(StringView text) {
        ok = ok && out.TryAppend(text);
    }
    void Number(int value) {
        char buf[24];
        snprintf(buf, sizeof buf, "%d", value);
        Add(buf);
    }
    void UInt32(uint32_t value) {
        char buf[24];
        snprintf(buf, sizeof buf, "%u", static_cast<unsigned>(value));
        Add(buf);
    }
    void Int64(int64_t value) {
        char buf[32];
        snprintf(buf, sizeof buf, "%lld", static_cast<long long>(value));
        Add(buf);
    }
    void Double(double value) {
        if (!isfinite(value)) {
            Add("null");
            return;
        }
        if (value == 0.0) {
            value = 0.0;
        }
        char buf[48];
        snprintf(buf, sizeof buf, "%.6g", value);
        Add(buf);
    }
    void OptionalUInt32(const Optional<uint32_t>& value) {
        if (const uint32_t* p = value.TryGet()) {
            UInt32(*p);
        } else {
            Add("null");
        }
    }
    void OptionalDouble(const Optional<double>& value) {
        if (const double* p = value.TryGet()) {
            Double(*p);
        } else {
            Add("null");
        }
    }
    void OptionalId(const Optional<uint64_t>& value) {
        if (const uint64_t* p = value.TryGet()) {
            Id(*p);
        } else {
            Add("null");
        }
    }
    void ObservedFieldJson(const ObservedField& field) {
        Text(field.name);
        Add(":");
        switch (field.kind) {
            case ObservedValueKind::Int64:
                Int64(field.intValue);
                break;
            case ObservedValueKind::Double:
                Double(field.doubleValue);
                break;
            case ObservedValueKind::Bool:
                Add(field.boolValue ? "true" : "false");
                break;
            case ObservedValueKind::Text:
                Text(field.textValue);
                break;
            case ObservedValueKind::Null:
            default:
                Add("null");
                break;
        }
    }
    void StatsJson(const RuntimeStatsSnapshot& st) {
        Add("{\"aliveEntities\":");
        UInt32(st.aliveEntities);
        Add(",\"drawCalls\":");
        OptionalUInt32(st.drawCalls);
        Add(",\"batchBreaks\":");
        OptionalUInt32(st.batchBreaks);
        Add(",\"cpuFrameMs\":");
        OptionalDouble(st.cpuFrameMs);
        Add(",\"scriptHeapBytes\":");
        OptionalId(st.scriptHeapBytes);
        Add(",\"deferredOverflowCount\":");
        OptionalUInt32(st.deferredOverflowCount);
        Add(",\"droppedBacklogSeconds\":");
        OptionalDouble(st.droppedBacklogSeconds);
        Add("}");
    }
    void EntityJson(const ObservedEntity& e) {
        Add("{\"handle\":");
        Id(e.handle, true);
        Add(",\"name\":");
        OptionalText(e.name);
        Add(",\"tag\":");
        OptionalText(e.tag);
        Add(",\"position2d\":[");
        Double(e.posX);
        Add(",");
        Double(e.posY);
        Add("],\"aabb2d\":");
        if (e.hasAabb) {
            Add("[");
            Double(e.aabbMinX);
            Add(",");
            Double(e.aabbMinY);
            Add(",");
            Double(e.aabbMaxX);
            Add(",");
            Double(e.aabbMaxY);
            Add("]");
        } else {
            Add("null");
        }
        Add(",\"observed\":{");
        bool firstField = true;
        if (e.observed.Data() != nullptr) {
            for (size_t i = 0; i < e.observed.Size(); ++i) {
                const ObservedField& field = e.observed[i];
                if (field.name.Data() == nullptr || field.name.Size() == 0) {
                    continue;
                }
                if (!firstField) {
                    Add(",");
                }
                firstField = false;
                ObservedFieldJson(field);
            }
        }
        Add("}}");
    }
    void Id(uint64_t value, bool hex = false) {
        char buf[32];
        snprintf(buf, sizeof buf, hex ? "\"0x%016llx\"" : "\"%llu\"", static_cast<unsigned long long>(value));
        Add(buf);
    }
    void Text(StringView s) {
        Add("\"");
        for (size_t i = 0; i < s.Size(); ++i) {
            uint8_t c = s[i];
            if (c == '"' || c == '\\' || c < 32) {
                char esc[8];
                snprintf(esc, sizeof esc, "\\u%04x", unsigned(c));
                Add(esc);
            } else {
                size_t first = i;
                while (i + 1 < s.Size() && uint8_t(s[i + 1]) >= 32 && s[i + 1] != '"' && s[i + 1] != '\\') {
                    ++i;
                }
                Add({s.Data() + first, i - first + 1});
            }
        }
        Add("\"");
    }
    void OptionalText(StringView s) {
        if (s.Data() == nullptr || s.Size() == 0) {
            Add("null");
        } else {
            Text(s);
        }
    }
    void DomJson(Layout l) {
        Add("{\"viewport\":[");
        UInt32(l.width);
        Add(",");
        UInt32(l.height);
        Add("],\"metricsRevision\":");
        Id(l.metricsRevision);
        Add(",\"layoutRevision\":");
        Id(l.layoutRevision);
        Add(",\"overflowElements\":[");
        bool first = true;
        for (size_t i = 0; i < l.elements.Size(); ++i) {
            auto& e = l.elements[i];
            if (e.x < 0 || e.y < 0 || int64_t(e.x) + e.w > l.width || int64_t(e.y) + e.h > l.height) {
                if (!first) {
                    Add(",");
                }
                first = false;
                Text(e.id);
            }
        }
        Add("],\"elements\":[");
        for (size_t i = 0; i < l.elements.Size(); ++i) {
            auto& e = l.elements[i];
            if (i) {
                Add(",");
            }
            Add("{\"id\":");
            Text(e.id);
            Add(",\"tag\":");
            Text(e.tag);
            Add(",\"text\":");
            Text(e.text);
            Add(",\"rect\":[");
            Number(e.x);
            Add(",");
            Number(e.y);
            Add(",");
            Number(e.w);
            Add(",");
            Number(e.h);
            Add("],\"visible\":");
            Add(e.visible ? "true" : "false");
            Add(",\"clickable\":");
            Add(e.clickable ? "true}" : "false}");
        }
        Add("]}");
    }
    void DiagnosticsJson(uint64_t sessionId, StringView buildId, uint64_t worldKey, uint64_t frameId, uint64_t simTick,
                         const DiagnosticsSources& ds, diag::LogRecord& scratchRec,
                         Span<diag::MetricSnapshotEntry> scratchMetrics) {
        Add("{\"sessionId\":");
        Id(sessionId);
        Add(",\"buildId\":");
        OptionalText(buildId);
        Add(",\"worldKey\":");
        Id(worldKey, true);
        Add(",\"frameId\":");
        if (frameId != 0) {
            Id(frameId);
        } else {
            Add("null");
        }
        Add(",\"simTick\":");
        Id(simTick);
        Add(",\"logger\":");
        if (ds.logger != nullptr) {
            const size_t count = ds.logger->RecordCount();
            Add("{\"recordCount\":");
            Number(static_cast<int>(count));
            Add(",\"totalEmitted\":");
            Id(ds.logger->TotalEmitted());
            Add(",\"suppressedDuplicates\":");
            Id(ds.logger->TotalSuppressedDuplicates());
            Add(",\"overwrittenRecords\":");
            Id(ds.logger->OverwrittenRecordCount());
            Add(",\"redactions\":");
            Number(static_cast<int>(ds.logger->CumulativeRedactions().Total()));
            Add(",\"records\":[");
            bool firstRec = true;
            for (size_t i = 0; i < count; ++i) {
                if (!ds.logger->CopyRecordAt(i, scratchRec)) {
                    continue;
                }
                if (!firstRec) {
                    Add(",");
                }
                firstRec = false;
                Add("{\"level\":");
                Text(diag::LogLevelName(scratchRec.level));
                Add(",\"errorCode\":");
                Number(static_cast<int>(scratchRec.errorCode));
                Add(",\"timestampMs\":");
                Id(scratchRec.timestampMs);
                Add(",\"frameId\":");
                Id(scratchRec.frameId);
                Add(",\"simTick\":");
                Id(scratchRec.simTick);
                Add(",\"worldKey\":");
                Id(scratchRec.worldKey, true);
                Add(",\"suppressed\":");
                Number(static_cast<int>(scratchRec.suppressedSinceLastEmit));
                Add(",\"category\":");
                Text(scratchRec.category);
                Add(",\"message\":");
                Text(scratchRec.redactedMessage);
                Add("}");
            }
            Add("]}");
        } else {
            Add("null");
        }
        Add(",\"failureCapture\":");
        if (ds.failureCapture != nullptr) {
            const bool has = ds.failureCapture->HasCapturedFailure();
            Add("{\"hasFailure\":");
            Add(has ? "true" : "false");
            Add(",\"subsequentAttempts\":");
            Id(ds.failureCapture->SubsequentAttemptCount());
            if (has) {
                Add(",\"firstErrorCode\":");
                Number(static_cast<int>(ds.failureCapture->FirstErrorCode()));
                Add(",\"signalCode\":");
                Number(ds.failureCapture->SignalOrExceptionCode());
                Add(",\"frameId\":");
                Id(ds.failureCapture->FrameId());
                Add(",\"simTick\":");
                Id(ds.failureCapture->SimTick());
                Add(",\"worldKey\":");
                Id(ds.failureCapture->WorldKey(), true);
                Add(",\"memoryHighWaterBytes\":");
                Id(ds.failureCapture->MemoryHighWaterBytes());
                Add(",\"memoryTrusted\":");
                Add(ds.failureCapture->MemoryTrusted() ? "true" : "false");
                Add(",\"buildId\":");
                OptionalText(ds.failureCapture->BuildId());
                Add(",\"message\":");
                Text(ds.failureCapture->RedactedMessage());
            } else {
                Add(",\"firstErrorCode\":null,\"signalCode\":null,\"frameId\":null,\"simTick\":null,"
                    "\"worldKey\":null,\"memoryHighWaterBytes\":null,\"memoryTrusted\":null,"
                    "\"buildId\":null,\"message\":null");
            }
            Add("}");
        } else {
            Add("null");
        }
        Add(",\"crashMarker\":");
        if (ds.crashMarker != nullptr) {
            const auto status = diag::CrashMarkerStateMachine::InspectIntegrity(*ds.crashMarker);
            const bool valid = (status == diag::CrashMarkerIntegrityStatus::Valid);
            Add("{\"integrity\":");
            Text(diag::CrashMarkerIntegrityStatusName(status));
            Add(",\"valid\":");
            Add(valid ? "true" : "false");
            if (valid) {
                Add(",\"sessionId\":");
                Id(ds.crashMarker->sessionId);
                Add(",\"buildId\":");
                Text(ds.crashMarker->buildId);
                Add(",\"active\":");
                Add(ds.crashMarker->active ? "true" : "false");
                Add(",\"cleanShutdown\":");
                Add(ds.crashMarker->cleanShutdown ? "true" : "false");
                Add(",\"confirmedCrash\":");
                Add(ds.crashMarker->confirmedCrashFlag ? "true" : "false");
                Add(",\"lastTick\":");
                Id(ds.crashMarker->lastTick);
                Add(",\"outcome\":");
                if (ds.exitEvidence != nullptr) {
                    const auto outcome =
                        diag::CrashMarkerStateMachine::ClassifyResidualMarker(*ds.crashMarker, *ds.exitEvidence);
                    Text(diag::CrashMarkerOutcomeName(outcome));
                } else {
                    Add("null");
                }
            } else {
                Add(",\"sessionId\":null,\"buildId\":null,\"active\":null,\"cleanShutdown\":null,"
                    "\"confirmedCrash\":null,\"lastTick\":null,\"outcome\":null");
            }
            Add("}");
        } else {
            Add("null");
        }
        Add(",\"metrics\":");
        if (ds.metricsServer != nullptr) {
            uint64_t dropped = 0;
            const size_t count =
                ds.metricsServer->CaptureSnapshot(scratchMetrics.Data(), scratchMetrics.Size(), &dropped);
            Add("{\"dropped\":");
            Id(dropped);
            Add(",\"entries\":[");
            for (size_t i = 0; i < count; ++i) {
                if (i) {
                    Add(",");
                }
                const auto& e = scratchMetrics[i];
                Add("{\"id\":");
                Number(static_cast<int>(e.id));
                Add(",\"name\":");
                Text(e.name);
                Add(",\"state\":");
                Text(diag::MetricStateName(e.value.state));
                Add(",\"value\":");
                if (e.value.IsAvailable()) {
                    Double(e.value.value);
                    Add(",\"unavailableReason\":null");
                } else {
                    Add("null,\"unavailableReason\":");
                    Text(diag::UnavailableReasonName(e.value.reason));
                }
                Add(",\"samples\":");
                Id(e.value.sampleCount);
                Add("}");
            }
            Add("]");
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            if (ds.frameProfiler && &ds.frameProfiler->Metrics() == ds.metricsServer) {
                const auto& profiler = *ds.frameProfiler;
                auto frameJson = [this](const diag::FrameIdentity& frame) {
                    if (frame.attempt == 0) {
                        Add("null");
                        return;
                    }
                    Add("{\"attempt\":");
                    Id(frame.attempt);
                    Add(",\"presentedFrame\":");
                    Id(frame.presentedFrame, true);
                    Add(",\"worldKey\":");
                    Id(frame.worldKey, true);
                    Add(",\"simTick\":");
                    Id(frame.simTick);
                    Add(",\"deviceGeneration\":");
                    Id(frame.deviceGeneration);
                    Add("}");
                };
                Add(",\"cpuFrame\":");
                frameJson(profiler.Latest());
                Add(",\"gpuSubmission\":");
                frameJson(profiler.GpuSubmission());
                Add(",\"gpuPass\":");
                if (profiler.GpuSubmission().attempt != 0) {
                    const auto& pass = profiler.LatestGpuPass();
                    Add("{\"name\":");
                    Text(pass.passName);
                    Add(",\"queue\":");
                    Number(static_cast<int>(pass.queueIndex));
                    Add(",\"queryId\":");
                    Id(pass.queryId);
                    Add(",\"readbackFrame\":");
                    Id(pass.readbackFrameId);
                    Add("}");
                } else {
                    Add("null");
                }
                Add(",\"pendingGpuQueries\":");
                Id(profiler.Gpu().PendingCount());
                Add(",\"droppedGpuQueries\":");
                Id(profiler.Gpu().DroppedSubmissionCount());
                Add(",\"droppedCpuEvents\":");
                Id(profiler.Cpu().EventRing().DroppedCount());
                Add(",\"writeFailures\":");
                Id(profiler.WriteFailures());
            }
#endif
            Add("}");
        } else {
            Add("null");
        }
        Add("}");
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    void JobPoolTelemetryJson(uint64_t seq, const diag::JobPoolTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"requestedPolicy\":");
        Number(static_cast<int>(t.requestedPolicy));
        Add(",\"activeWorkers\":");
        UInt32(t.activeWorkers);
        Add(",\"waves\":");
        Id(t.waves);
        Add(",\"claimed\":");
        Id(t.claimed);
        Add(",\"returned\":");
        Id(t.returned);
        Add(",\"stolen\":");
        Id(t.stolen);
        Add(",\"queuePeak\":");
        UInt32(t.queuePeak);
        Add("}");
    }
    void UiSubsystemTelemetryJson(uint64_t seq, const diag::UiSubsystemTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"activeThemeId\":");
        Text(StringView(t.activeThemeId));
        Add(",\"textLayoutEpoch\":");
        Id(t.textLayoutEpoch);
        Add(",\"colorEmojiGlyphCount\":");
        UInt32(t.colorEmojiGlyphCount);
        Add(",\"virtualListActiveCount\":");
        UInt32(t.virtualListActiveCount);
        Add(",\"activeToastCount\":");
        UInt32(t.activeToastCount);
        Add("}");
    }
    void VfxSubsystemTelemetryJson(uint64_t seq, const diag::VfxSubsystemTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"activeInstances\":");
        UInt32(t.activeInstances);
        Add(",\"activeGpuGroups\":");
        UInt32(t.activeGpuGroups);
        Add(",\"activeCpuGroups\":");
        UInt32(t.activeCpuGroups);
        Add(",\"droppedSpawns\":");
        Id(t.droppedSpawns);
        Add(",\"fallbackCount\":");
        Id(t.fallbackCount);
        Add("}");
    }
    void ScriptHotReloadTelemetryJson(uint64_t seq, const diag::ScriptHotReloadTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"reloadGeneration\":");
        Id(t.reloadGeneration);
        Add(",\"lastReloadDurationUs\":");
        Id(t.lastReloadDurationUs);
        Add(",\"structuredErrorCount\":");
        UInt32(t.structuredErrorCount);
        Add(",\"activeAliasCount\":");
        UInt32(t.activeAliasCount);
        Add("}");
    }
    void MemoryResidencyTelemetryJson(uint64_t seq, const diag::MemoryResidencyTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"totalActiveBytes\":");
        Id(t.totalActiveBytes);
        Add(",\"globalPeakBytes\":");
        Id(t.globalPeakBytes);
        Add(",\"liveAllocCount\":");
        Id(t.liveAllocCount);
        Add(",\"refusedFreeRetries\":");
        Id(t.refusedFreeRetries);
        Add(",\"lastTrimReclaimedBytes\":");
        Id(t.lastTrimReclaimedBytes);
        Add(",\"lastTrimSkippedPinnedPools\":");
        UInt32(t.lastTrimSkippedPinnedPools);
        Add(",\"sizeHistogram\":[");
        for (size_t i = 0u; i < diag::MemoryResidencyTelemetry::kSizeHistogramBuckets; ++i) {
            if (i > 0u) {
                Add(",");
            }
            Id(t.sizeHistogram[i]);
        }
        Add("]}");
    }
    void FrameTimingTelemetryJson(uint64_t seq, const diag::FrameTimingTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"p50Us\":");
        Id(t.p50Us);
        Add(",\"p95Us\":");
        Id(t.p95Us);
        Add(",\"p99Us\":");
        Id(t.p99Us);
        Add(",\"maxUs\":");
        Id(t.maxUs);
        Add(",\"meanUs\":");
        Id(t.meanUs);
        Add(",\"sampleCount\":");
        UInt32(t.sampleCount);
        Add(",\"hitstopActive\":");
        Add(t.hitstopActive ? "true" : "false");
        Add(",\"timeScaleMilli\":");
        UInt32(t.timeScaleMilli);
        Add("}");
    }
    void RenderBatchShaderTelemetryJson(uint64_t seq, const diag::RenderBatchShaderTelemetry& t) {
        Add("{\"sequence\":");
        Id(seq);
        Add(",\"totalBatches\":");
        UInt32(t.totalBatches);
        Add(",\"mergedDrawCalls\":");
        UInt32(t.mergedDrawCalls);
        Add(",\"breaksByTexture\":");
        UInt32(t.breaksByTexture);
        Add(",\"breaksByPipeline\":");
        UInt32(t.breaksByPipeline);
        Add(",\"breaksByBlend\":");
        UInt32(t.breaksByBlend);
        Add(",\"breaksByScissorClip\":");
        UInt32(t.breaksByScissorClip);
        Add(",\"psoCacheHits\":");
        Id(t.psoCacheHits);
        Add(",\"psoPrewarmHits\":");
        Id(t.psoPrewarmHits);
        Add(",\"psoColdCompiles\":");
        Id(t.psoColdCompiles);
        Add(",\"psoMaxColdCompileUs\":");
        Id(t.psoMaxColdCompileUs);
        Add("}");
    }
#endif
};
void ResetPatch(detail::Patch& p) noexcept {
    p.id = 0;
    p.digest = 0;
    p.script = false;
    p.delta = 1;
    p.left = 2;
    p.bindScore = true;
    memset(p.source, 0, sizeof(p.source));
}
} // namespace
struct LocalProbe::State {
    struct Submission {
        uint64_t deviceEpoch = 0, frameId = 0;
        uint64_t sessionId = 0, worldEpoch = 0, worldKey = 0;
        uint64_t tick = 0, inputSeq = 0, domVersion = 0, metricsRevision = 0, stateHash = 0;
        CaptureSource source = CaptureSource::None;
    };
    Submission submitted{};
    uint64_t completedGpuEpoch = 0;

    Session info;
    WorldManager worlds;
    SceneWorld* world = nullptr;
    Timeline timeline;
    EntityRef player{};
    script::ScriptServer server;
    script::IScriptLanguage& language;
    Unique<script::ScriptGroup> group;
    script::Slot slot{};
    input::InputRouter router;
    input::DeviceId keys{}, mouse{};
    Presentation* dom;
    Readback* pixels;
    GpuCaptureSource* gpuCapture;
    WorldStateSource* worldSource;
    uint64_t seed, sequence = 0, consumed = 0, lastSequence = 0, accepted = 0, lastHit = 0;
    uint64_t pendingHitTarget = 0;
    char pendingHitId[64]{};
    char lastHitId[64]{};
    uint64_t capture = 0, captureTick = 0, deviceEpoch = 0;
    uint64_t captureSessionId = 0, captureWorldEpoch = 0, captureWorldKey = 0, captureBundleDigest = 0;
    uint64_t captureInputSeq = 0, captureDomVersion = 0, captureMetricsRev = 0, captureStateHash = 0;
    uint64_t captureSubmittedFrameId = 0, captureSubmitEndNs = 0, captureSubmitDurationNs = 0;
    CaptureSource captureSource = CaptureSource::None;
    bool captureIsGpu = false;
    bool capturePresented = false;
    FrozenLayout captureFrozenDom{};
    unsigned width = 0, polls = 0;
    detail::Patch patch{}, active{}, scratchPatch{};
    CompileCheckReport scratchReport{};
    diag::LogRecord scratchLogRecord{};
    diag::MetricSnapshotEntry scratchMetrics[diag::DiagnosticsServer::kMaxMetrics]{};
    ObservedField scratchStandaloneFields[script::kFields]{};
    char scratchStandaloneFieldNames[script::kFields][24]{};
    Injection queue[64]{};
    unsigned queued = 0, clicks = 0;
    Error failure{};
    uint64_t revision = 1;
    State(AllocatorContext a, Config cfg, uint64_t epoch, uint64_t initial)
        : info{1, cfg.profile, cfg.permissions & kAll, cfg.sessionId, epoch, 0, cfg.bundleDigest, 0, {}},
          worlds(a, cfg.sessionId, epoch), timeline(a), language(cfg.language ? *cfg.language : detail::Rules()),
          dom(cfg.dom), pixels(cfg.pixels), gpuCapture(cfg.gpuCapture), worldSource(cfg.worldSource), seed(initial) {
        CopyBoundedText(info.buildId, sizeof(info.buildId), cfg.buildId);
        if (!dom) {
            info.capabilities &= ~Dom;
        }
        if (!pixels && !gpuCapture) {
            info.capabilities &= ~Capture;
        }
        if (!(info.capabilities & Dom)) {
            dom = nullptr;
        }
    }
    void ClearCapture() noexcept {
        capture = 0;
        captureIsGpu = false;
        capturePresented = false;
        captureSubmittedFrameId = 0;
        captureStateHash = 0;
        captureSubmitEndNs = 0;
        captureSubmitDurationNs = 0;
        captureSource = CaptureSource::None;
        polls = 0;
        captureFrozenDom = FrozenLayout{};
    }
    ~State() {
        if (capture) {
            if (captureIsGpu && gpuCapture) {
                gpuCapture->CancelGpuCapture(capture);
            } else if (pixels) {
                pixels->Cancel(capture);
            }
        }
    }
    bool Alive() const {
        return world != nullptr && world->Entities().IsAlive(player.local) && !world->Entities().Pending(player.local);
    }
    int ObservedPrimaryInt() {
        auto instance = (Alive() && group) ? group->Resolve(slot) : nullptr;
        if (!instance) {
            return 0;
        }
        auto& state = instance->State();
        for (unsigned i = 0; i < state.count && i < script::kFields; ++i) {
            if (state.fields[i].usage & script::Observe) {
                return state.fields[i].value;
            }
        }
        return 0;
    }
    ViewState View() {
        return {info.currentTick, revision, ObservedPrimaryInt(), active.left, active.bindScore};
    }
    uint64_t Hash() {
        if (worldSource != nullptr) {
            return worldSource->QueryWorld().stateHash;
        }
        uint64_t digest = 14695981039346656037ull;
        auto add = [&](uint64_t value) {
            for (unsigned i = 0; i < 8; ++i) {
                digest = (digest ^ uint8_t(value)) * 1099511628211ull;
                value >>= 8;
            }
        };
        add(seed);
        add(info.currentTick);
        add(timeline.Random().state);
        add(timeline.Random().inc);
        add(Alive() ? player.local.raw : 0);
        add(ObservedPrimaryInt());
        add(consumed);
        if (Alive()) {
            auto& m = world->Tree().Get(player.local)->worldMatrix;
            uint32_t bits;
            const float values[] = {m.m00, m.m01, m.m02, m.m10, m.m11, m.m12};
            for (float f : values) {
                memcpy(&bits, &f, sizeof bits);
                add(bits);
            }
        }
        return digest;
    }
    static uint64_t HitTest(void* user, Vec2 pos) {
        auto& s = *static_cast<State*>(user);
        if (!s.dom) {
            return 0;
        }
        auto l = s.dom->Query(s.View());
        for (size_t i = l.elements.Size(); i > 0; --i) {
            auto& e = l.elements[i - 1];
            if (e.visible && e.clickable && static_cast<double>(pos.x) >= static_cast<double>(e.x) &&
                static_cast<double>(pos.x) < static_cast<double>(e.x) + static_cast<double>(e.w) &&
                static_cast<double>(pos.y) >= static_cast<double>(e.y) &&
                static_cast<double>(pos.y) < static_cast<double>(e.y) + static_cast<double>(e.h)) {
                s.pendingHitTarget = static_cast<uint64_t>(i);
                CopyBoundedText(s.pendingHitId, sizeof(s.pendingHitId), e.id);
                return s.pendingHitTarget;
            }
        }
        return 0;
    }
    static void Pointer(void* user, const input::PointerEvent& e) {
        auto& s = *static_cast<State*>(user);
        if (e.kind == input::EventKind::Up && e.target) {
            ++s.clicks;
            s.lastHit = e.target;
            if (e.target == s.pendingHitTarget && s.pendingHitId[0] != '\0') {
                CopyBoundedText(s.lastHitId, sizeof(s.lastHitId), StringView(s.pendingHitId));
            }
            s.lastSequence = e.sequence;
        }
    }
    Result<void> Start(AllocatorContext a) {
        if (worldSource != nullptr) {
            const WorldSnapshotView wv = worldSource->QueryWorld();
            info.worldKey = wv.worldKey ? wv.worldKey : UINT64_C(1);
            info.currentTick = wv.tick;
            revision = wv.revision ? wv.revision : 1u;
            return {};
        }
        auto key = worlds.Create();
        if (!key) {
            return key.GetError();
        }
        info.worldKey = key.Value();
        world = worlds.Find(info.worldKey);
        auto h = world->Spawn({1, 1}, {}, Transform2D::Translation({8, 6}));
        if (!h) {
            return h.GetError();
        }
        player = {world->Key(), h.Value()};
        ReplayHeader header{};
        header.hz = 60;
        header.seed = seed;
        auto initialLog = MakeUnique<InputLog>(a, header);
        if (!initialLog) {
            return Fail(ErrorCode::OutOfMemory, "input log");
        }
        if (!world->Refresh() || !timeline.Configure(header, *initialLog, false) ||
            !server.Register(language)) {
            return Fail(ErrorCode::InvalidState, "world initialization");
        }
        timeline.SetVelocity(0);
        group = MakeUnique<script::ScriptGroup>(a, server, worlds, world->Key());
        if (!group) {
            return Fail(ErrorCode::OutOfMemory, "script group");
        }
        script::ScriptDiagnostic diag{};
        auto load = group->Load(detail::Asset(language, detail::kDefault), diag);
        if (!load) {
            return load;
        }
        auto attached = group->Attach(player);
        if (!attached) {
            return attached.GetError();
        }
        slot = attached.Value();
        using namespace input;
        ActionMap mapping;
        ActionDef hit{1};
        InputBinding binding{1, 1, DeviceKind::Virtual, 1};
        if (!mapping.Load(a, {&hit, 1}, {&binding, 1}) ||
            !router.Initialize(a, {info.sessionId, world->Key(), 0}, mapping, InputSource::Live, 256,
                               {this, HitTest, Pointer})) {
            return Fail(ErrorCode::InvalidState, "input initialization");
        }
        auto device = router.Connect(DeviceKind::Virtual, 0);
        if (!device) {
            return device.GetError();
        }
        keys = device.Value();
        if (dom) {
            auto l = dom->Query(View());
            camera::ScreenAdapter adapter;
            camera::ScreenAdapterConfig cfg{};
            cfg.designWidth = static_cast<float>(l.width);
            cfg.designHeight = static_cast<float>(l.height);
            camera::SurfaceMetrics metrics{};
            metrics.logicalWidth = l.width;
            metrics.logicalHeight = l.height;
            metrics.rawDpr = 1;
            metrics.revision = l.metricsRevision;
            if (!adapter.Configure(cfg) || !adapter.CommitMetrics(metrics) || !router.SetSurface(adapter)) {
                return Fail(ErrorCode::InvalidState, "viewport");
            }
            device = router.Connect(DeviceKind::Mouse, 0);
            if (!device) {
                return device.GetError();
            }
            mouse = device.Value();
        }
        timeline.onStage = {[](void* user, SceneStage stage) {
                                auto& s = *static_cast<State*>(user);
                                if (stage == SceneStage::FixedUpdate) {
                                    s.failure = s.Apply();
                                }
                            },
                            this};
        timeline.onTick = {[](void* user, const SceneWorld&) -> Result<void> {
                               auto& s = *static_cast<State*>(user);
                               if (!s.failure.IsOk()) {
                                   return s.failure;
                               }
                               if (s.Alive()) {
                                   auto& m = s.world->Tree().Get(s.player.local)->worldMatrix;
                                   if (!isfinite(m.m00) || !isfinite(m.m01) || !isfinite(m.m02) ||
                                       !isfinite(m.m10) || !isfinite(m.m11) || !isfinite(m.m12)) {
                                       return Fail(ErrorCode::InvalidEncoding, "nonfinite transform");
                                   }
                               }
                               return {};
                           },
                           this};
        return {};
    }
    Error Apply() {
        using namespace input;
        uint64_t tick = timeline.State().tick;
        unsigned keep = 0;
        clicks = 0;
        for (unsigned i = 0; i < queued; ++i) {
            auto e = queue[i];
            if (e.targetTick != tick) {
                queue[keep++] = e;
                continue;
            }
            HostEvent raw{e.action == Action::Click ? mouse : keys, EventKind::Down, 1, {float(e.x), float(e.y)}};
            auto down = router.Collect(raw, ++sequence);
            if (!down) {
                return down.GetError();
            }
            raw.kind = EventKind::Up;
            auto up = router.Collect(raw, ++sequence);
            if (!up) {
                return up.GetError();
            }
            ++consumed;
        }
        queued = keep;
        auto frame = router.Step(tick);
        if (!frame) {
            return frame.GetError();
        }
        auto edges = frame.Value()->Edges();
        for (size_t i = 0; i < edges.Size(); ++i) {
            if (edges[i].kind == EdgeKind::Press && edges[i].action == 1) {
                ++clicks;
                if (edges[i].sequence > lastSequence) {
                    lastSequence = edges[i].sequence;
                }
            }
        }
        for (unsigned i = 0; i < clicks; ++i) {
            auto instance = group->Resolve(slot);
            if (!instance) {
                return Fail(ErrorCode::InvalidHandle, "missing player");
            }
            script::ScriptDiagnostic diag{};
            auto result = instance->Call(active.delta, diag);
            if (!result) {
                return result.GetError();
            }
            ++revision;
        }
        return {};
    }
};
LocalProbe::LocalProbe() = default;
LocalProbe::~LocalProbe() = default;
uint64_t LocalProbe::NowNs() const noexcept {
    return m_config.clockNs ? m_config.clockNs(m_config.clockUser) : 0u;
}
Session LocalProbe::Info() const {
    return m_state ? m_state->info : Session{0, BuildProfile::Shipping, 0};
}
ObservationStats LocalProbe::Stats() const {
    ObservationStats stats{};
    stats.inFlightCaptures = (m_state && m_state->capture) ? 1u : 0u;
    stats.completedCaptures = m_completedCaptures;
    stats.canceledCaptures = m_canceledCaptures;
    stats.failedCaptures = m_failedCaptures;
    stats.peakObservationBytes = m_peakObservationBytes;
    stats.lastCompleted = m_lastCompletedMetrics;
    return stats;
}
EntityRef LocalProbe::Player() const {
    return m_state ? m_state->player : EntityRef{};
}
void LocalProbe::SetTelemetryCollector(const diag::TelemetryCollector* collector) noexcept {
    if (!m_busy) {
        m_config.diagnostics.telemetryCollector = collector;
    }
}
Result<Session> LocalProbe::Open(AllocatorContext alloc, Config cfg, uint64_t seed) {
    auto gate = Negotiate(cfg);
    if (!gate) {
        return gate.GetError();
    }
    if (cfg.buildId.Data() != nullptr && !diag::IsValidBuildId(cfg.buildId)) {
        return Fail(ErrorCode::InvalidArgument, "invalid buildId");
    }
    if (m_state || m_busy) {
        return Fail(ErrorCode::AlreadyExists, "session open");
    }
    Guard lock(m_busy);
    m_alloc = alloc;
    m_config = cfg;
    memset(m_buildId, 0, sizeof(m_buildId));
    if (cfg.buildId.Data() != nullptr && cfg.buildId.Size() > 0) {
        CopyBoundedText(m_buildId, sizeof(m_buildId), cfg.buildId);
        m_config.buildId = StringView(m_buildId);
    } else {
        m_config.buildId = StringView{};
    }
    m_last = 0;
    m_lastGpuFrameId = 0;
    m_lastSwEpoch = 0;
    m_lastSwFrameId = 0;
    m_completedCaptures = 0;
    m_canceledCaptures = 0;
    m_failedCaptures = 0;
    m_peakObservationBytes = 0;
    m_lastCompletedMetrics = CaptureMetrics{};
    auto result = Rebuild(seed);
    if (!result) {
        memset(m_buildId, 0, sizeof(m_buildId));
        m_config = Config{0, 0};
        return result.GetError();
    }
    return Info();
}
Result<void> LocalProbe::Close() {
    if (m_busy) {
        return Fail(ErrorCode::InvalidState, "session busy");
    }
    Guard lock(m_busy);
    if (m_state && m_state->capture) {
        ++m_canceledCaptures;
    }
    m_state.Reset();
    memset(m_buildId, 0, sizeof(m_buildId));
    m_config = Config{0, 0};
    m_last = 0;
    m_lastGpuFrameId = 0;
    m_lastSwEpoch = 0;
    m_lastSwFrameId = 0;
    return {};
}
Result<void> LocalProbe::Rebuild(uint64_t seed) {
    if (m_lastWorldEpoch == UINT64_MAX) {
        return Fail(ErrorCode::Overflow, "probe world epoch exhausted");
    }
    auto next = MakeUnique<State>(m_alloc, m_alloc, m_config, m_lastWorldEpoch + 1u, seed);
    if (!next) {
        return Fail(ErrorCode::OutOfMemory, "session");
    }
    auto init = next->Start(m_alloc);
    if (!init) {
        return init;
    }
    if (m_state && m_state->capture) {
        ++m_canceledCaptures;
    }
    if (m_state) {
        next->submitted = m_state->submitted;
        next->completedGpuEpoch = m_state->completedGpuEpoch;
    }
    ++m_lastWorldEpoch;
    m_state = std::move(next);
    return {};
}
Error LocalProbe::Check(Request r, Capability cap) {
    auto session = Info();
    if (!m_state || m_busy) {
        return Fail(ErrorCode::InvalidState, "session busy or closed");
    }
    if (session.sessionId != r.sessionId || session.worldEpoch != r.worldEpoch) {
        return Fail(ErrorCode::InvalidHandle, "stale session or epoch");
    }
    if (!r.requestId || r.requestId <= m_last) {
        return Fail(ErrorCode::DuplicateKey, "request sequence");
    }
    m_last = r.requestId;
    if (m_state->world != nullptr && m_state->timeline.FailedTick() && cap != Reset && cap != Compile) {
        return Fail(ErrorCode::InvalidState, "failed timeline requires reset");
    }
    if (!(session.capabilities & cap)) {
        return Fail(ErrorCode::UnsupportedPlatform, "missing capability");
    }
    return {};
}
Result<void> LocalProbe::ResetWithSeed(Request r, uint64_t seed) {
    auto err = Check(r, Reset);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    return Rebuild(seed);
}
Result<void> LocalProbe::Destroy(Request r, EntityRef ref) {
    auto err = Check(r, Reset);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.worldSource != nullptr || s.world == nullptr) {
        return Fail(ErrorCode::UnsupportedPlatform, "external world source is read-only");
    }
    if (ref != s.player || !s.Alive()) {
        return Fail(ErrorCode::InvalidHandle, "entity");
    }
    auto dead = s.world->Destroy(ref);
    if (!dead) {
        return dead;
    }
    return s.world->Commit();
}
CompileCheckReport LocalProbe::CompileCheck(Request r, Span<const FileUpdate> files) {
    auto err = Check(r, Compile);
    if (!err.IsOk()) {
        CompileCheckReport report;
        report.count = 1;
        report.diagnostics[0] = {"<request>", 1, 1, err.code, "request rejected"};
        return report;
    }
    Guard lock(m_busy);
    ResetPatch(m_state->scratchPatch);
    return detail::Validate(files, m_state->scratchPatch, m_state->language, Info().worldKey);
}
Result<void> LocalProbe::InjectInput(Request r, Span<const Injection> batch) {
    auto err = Check(r, Inject);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.worldSource != nullptr || s.world == nullptr) {
        return Fail(ErrorCode::UnsupportedPlatform, "external world source is read-only");
    }
    if (batch.IsEmpty()) {
        return Fail(ErrorCode::InvalidArgument, "empty batch");
    }
    if (batch.Size() > 64 - s.queued) {
        return Fail(ErrorCode::OutOfCapacity, "input batch");
    }
    for (size_t i = 0; i < batch.Size(); ++i) {
        auto e = batch[i];
        if (e.targetTick <= s.info.currentTick || (e.action != Action::Hit && e.action != Action::Click)) {
            return Fail(ErrorCode::InvalidArgument, "action or tick");
        }
        if (e.action == Action::Click && !s.dom) {
            return Fail(ErrorCode::UnsupportedPlatform, "DOM required");
        }
    }
    for (size_t i = 0; i < batch.Size(); ++i) {
        s.queue[s.queued++] = batch[i];
    }
    s.accepted += batch.Size();
    return {};
}
StepReport LocalProbe::StepHeadless(Request r, unsigned ticks, Optional<double> dt) {
    StepReport report;
    report.startTick = report.endTick = Info().currentTick;
    report.error = Check(r, Step);
    if (!report.error.IsOk()) {
        return report;
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.worldSource != nullptr || s.world == nullptr) {
        report.error = Fail(ErrorCode::UnsupportedPlatform, "external world source is read-only");
        return report;
    }
    // A failed timeline may have written partial state. Only publish hashes
    // from completed ticks, and require a reset before reading this world.
    report.stateHash = s.Hash();
    if (!ticks || ticks > kMaxTicksPerRequest) {
        report.error = Fail(ErrorCode::InvalidArgument, "tick limit");
    } else if (dt.TryGet() && *dt.TryGet() != 1.0 / 60) {
        report.error = Fail(ErrorCode::VersionMismatch, "fixed dt");
    } else {
        for (unsigned i = 0; i < ticks; ++i) {
            auto step = s.timeline.StepFixedTicks(*s.world, 1);
            if (!step) {
                report.error = step.GetError();
                auto code = report.error.code;
                if (code == ErrorCode::InvalidEncoding) {
                    ++report.nanDetections;
                } else if (code == ErrorCode::OutOfCapacity || code == ErrorCode::Overflow ||
                           code == ErrorCode::OutOfMemory) {
                    ++report.capacityOverflows;
                } else if (report.error.sourceTag == "Script") {
                    ++report.scriptExceptions;
                } else {
                    ++report.assertionFailures;
                }
                break;
            }
            report.endTick = ++s.info.currentTick;
            report.stateHash = s.Hash();
        }
    }
    report.ok = report.error.IsOk();
    return report;
}
Result<String> LocalProbe::InspectSceneJson(Request r) {
    return InspectSceneImpl(r, nullptr);
}
Result<String> LocalProbe::InspectPresentedSceneJson(Request r, uint64_t presentedFrameId) {
    return InspectSceneImpl(r, &presentedFrameId);
}
Result<String> LocalProbe::InspectSceneImpl(Request r, const uint64_t* presentedFrameId) {
    auto err = Check(r, Inspect);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    ObservedEntity standaloneEntity{};
    WorldSnapshotView snapshot{};
    ViewState domView{};
    if (s.worldSource != nullptr) {
        snapshot = s.worldSource->QueryWorld();
        if (snapshot.worldKey == 0) {
            snapshot.worldKey = s.info.worldKey;
        }
        s.info.worldKey = snapshot.worldKey;
        s.info.currentTick = snapshot.tick;
        s.revision = snapshot.revision ? snapshot.revision : s.revision;
        domView = ViewState{snapshot.tick, s.revision, 0, 0, true};
    } else {
        snapshot.tick = s.info.currentTick;
        snapshot.worldKey = s.info.worldKey;
        snapshot.stateHash = s.Hash();
        snapshot.revision = s.revision;
        snapshot.inputAccepted = s.accepted;
        snapshot.inputConsumed = s.consumed;
        snapshot.inputLastSequence = s.lastSequence;
        snapshot.lastHitElementId = s.lastHitId[0] ? StringView(s.lastHitId) : StringView{};
        snapshot.stats.aliveEntities = static_cast<uint32_t>(s.world->Entities().AliveCount());
        if (s.Alive()) {
            const auto& pose = s.world->Tree().Get(s.player.local)->worldMatrix;
            const double x = static_cast<double>(static_cast<int>(pose.m02));
            const double y = static_cast<double>(static_cast<int>(pose.m12));
            size_t fieldCount = 0;
            if (auto* instance = s.group ? s.group->Resolve(s.slot) : nullptr) {
                const auto& st = instance->State();
                for (unsigned i = 0; i < st.count && i < script::kFields; ++i) {
                    if (!(st.fields[i].usage & script::Observe)) {
                        continue;
                    }
                    const char* fname = nullptr;
                    if (st.fields[i].id == 7u && st.typeGuid == 12u) {
                        fname = "score";
                    } else {
                        snprintf(s.scratchStandaloneFieldNames[fieldCount],
                                 sizeof(s.scratchStandaloneFieldNames[fieldCount]), "field_%u",
                                 static_cast<unsigned>(st.fields[i].id));
                        fname = s.scratchStandaloneFieldNames[fieldCount];
                    }
                    s.scratchStandaloneFields[fieldCount++] = ObservedField::Int(fname, st.fields[i].value);
                }
            }
            standaloneEntity.handle = s.player.local.raw;
            standaloneEntity.name = "Entity";
            standaloneEntity.tag = "actor";
            standaloneEntity.posX = x;
            standaloneEntity.posY = y;
            standaloneEntity.hasAabb = true;
            standaloneEntity.aabbMinX = x - 2.0;
            standaloneEntity.aabbMinY = y - 2.0;
            standaloneEntity.aabbMaxX = x + 2.0;
            standaloneEntity.aabbMaxY = y + 2.0;
            standaloneEntity.observed = Span<const ObservedField>(s.scratchStandaloneFields, fieldCount);
            snapshot.entities = Span<const ObservedEntity>(&standaloneEntity, 1u);
        }
        domView = s.View();
    }

    Json j{String(m_alloc)};
    j.Add("{\"sessionId\":");
    j.Id(r.sessionId);
    j.Add(",\"buildId\":");
    j.OptionalText(m_buildId[0] ? StringView(m_buildId) : StringView{});
    j.Add(",\"worldEpoch\":");
    j.Id(r.worldEpoch);
    j.Add(",\"worldKey\":");
    j.Id(snapshot.worldKey, true);
    j.Add(",\"capabilities\":");
    j.UInt32(s.info.capabilities);
    j.Add(",\"tick\":");
    j.Id(snapshot.tick);
    j.Add(",\"seed\":");
    j.Id(s.seed);
    j.Add(",\"stateHash\":");
    j.Id(snapshot.stateHash, true);
    if (snapshot.inputAvailable) {
        j.Add(",\"input\":{\"accepted\":");
        j.Id(snapshot.inputAccepted);
        j.Add(",\"consumed\":");
        j.Id(snapshot.inputConsumed);
        j.Add(",\"lastSequence\":");
        j.Id(snapshot.inputLastSequence);
        j.Add(",\"lastHit\":");
        j.OptionalText(snapshot.lastHitElementId);
        j.Add("}");
    } else {
        j.Add(",\"input\":null");
        if (snapshot.inputLastSequence != 0u) {
            // A raw watermark does not imply that the gameplay or UI action was applied.
            j.Add(",\"committedRawSequence\":");
            j.Id(snapshot.inputLastSequence);
        }
    }
    j.Add(",\"stats\":");
    if (presentedFrameId) {
        // CPU attribution belongs to the measured submission, even across same-tick redraws.
        bool matches = false;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        if (*presentedFrameId && m_config.diagnostics.frameProfiler) {
            const auto& frame = m_config.diagnostics.frameProfiler->Latest();
            matches = frame.presentedFrame == *presentedFrameId && frame.worldKey == snapshot.worldKey &&
                      frame.simTick == snapshot.tick;
        }
#endif
        if (!matches) {
            snapshot.stats.cpuFrameMs = {};
        }
    }
    j.StatsJson(snapshot.stats);
    j.Add(",\"entitiesComplete\":");
    j.Add(snapshot.entitiesComplete ? "true" : "false");
    j.Add(",\"entities\":[");
    if (snapshot.entities.Data() != nullptr) {
        for (size_t i = 0; i < snapshot.entities.Size(); ++i) {
            if (i > 0u) {
                j.Add(",");
            }
            j.EntityJson(snapshot.entities[i]);
        }
    }
    j.Add("],\"uiDom\":");
    if (s.dom) {
        j.DomJson(s.dom->Query(domView));
    } else {
        j.Add("null");
    }
    const bool hasRealGpu =
        s.gpuCapture && IsHardwareGpuSource(s.gpuCapture->Source()) && s.gpuCapture->SupportsReadback();
    const CaptureSource activeSource =
        hasRealGpu ? s.gpuCapture->Source()
                   : (s.pixels ? CaptureSource::SoftwareOffscreen : CaptureSource::None);
    j.Add(",\"capture\":{\"source\":");
    j.Text(CaptureSourceName(activeSource));
    j.Add(",\"gpuReadback\":");
    j.Add(hasRealGpu ? "true" : "false");
    j.Add(",\"inFlight\":");
    j.Add(s.capture ? "true" : "false");
    j.Add("}");
    if (s.gpuCapture) {
        j.Add(",\"gpu\":{\"source\":");
        j.Text(CaptureSourceName(s.gpuCapture->Source()));
        j.Add(",\"supportsReadback\":");
        j.Add(s.gpuCapture->SupportsReadback() ? "true" : "false");
        j.Add(",\"deviceEpoch\":");
        j.Id(s.gpuCapture->DeviceEpoch());
        j.Add(",\"lastSubmittedFrameId\":");
        j.Id(s.gpuCapture->LastSubmittedFrameId());
        j.Add("}");
    }
    const auto& ds = m_config.diagnostics;
    if (ds.logger || ds.failureCapture || ds.crashMarker || ds.metricsServer) {
        uint64_t diagFrameId = m_lastGpuFrameId ? m_lastGpuFrameId : m_lastSwFrameId;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        if (ds.frameProfiler) {
            const auto& frame = ds.frameProfiler->Latest();
            diagFrameId = frame.worldKey == snapshot.worldKey && frame.simTick == snapshot.tick
                              ? frame.presentedFrame : 0u;
        }
#endif
        j.Add(",\"diagnostics\":");
        if (presentedFrameId) {
            diagFrameId = *presentedFrameId;
        }
        j.DiagnosticsJson(s.info.sessionId, m_buildId[0] ? StringView(m_buildId) : StringView{}, snapshot.worldKey,
                          diagFrameId, snapshot.tick, ds, s.scratchLogRecord,
                          Span<diag::MetricSnapshotEntry>(s.scratchMetrics, diag::DiagnosticsServer::kMaxMetrics));
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (ds.telemetryCollector != nullptr) {
        const diag::SubsystemTelemetrySnapshot telemetry = ds.telemetryCollector->CaptureSnapshot();
        if (telemetry.HasJobs()) {
            j.Add(",\"jobs\":");
            j.JobPoolTelemetryJson(telemetry.jobsSequence, telemetry.jobs);
        }
        if (telemetry.HasUi()) {
            j.Add(",\"uiTheme\":");
            j.UiSubsystemTelemetryJson(telemetry.uiSequence, telemetry.ui);
        }
        if (telemetry.HasVfx()) {
            j.Add(",\"vfx\":");
            j.VfxSubsystemTelemetryJson(telemetry.vfxSequence, telemetry.vfx);
        }
        if (telemetry.HasScripting()) {
            j.Add(",\"scripting\":");
            j.ScriptHotReloadTelemetryJson(telemetry.scriptingSequence, telemetry.scripting);
        }
        if (telemetry.HasMemoryResidency()) {
            j.Add(",\"memoryResidency\":");
            j.MemoryResidencyTelemetryJson(telemetry.memoryResidencySequence, telemetry.memoryResidency);
        }
        if (telemetry.HasFrameTiming()) {
            j.Add(",\"frameTiming\":");
            j.FrameTimingTelemetryJson(telemetry.frameTimingSequence, telemetry.frameTiming);
        }
        if (telemetry.HasRenderBatchShader()) {
            j.Add(",\"renderBatchShader\":");
            j.RenderBatchShaderTelemetryJson(telemetry.renderBatchShaderSequence, telemetry.renderBatchShader);
        }
    }
#endif
    j.Add("}");
    if (!j.ok) {
        return Fail(ErrorCode::OutOfMemory, "snapshot");
    }
    return std::move(j.out);
}
Result<uint64_t> LocalProbe::SubmitGpuLocked(Request r, unsigned maxWidth, uint64_t presentedFrameId) {
    auto& s = *m_state;
    if (!maxWidth || maxWidth > kMaxCaptureDimension) {
        return Fail(ErrorCode::InvalidArgument, "capture width");
    }
    if (s.capture) {
        return Fail(ErrorCode::InvalidState, "capture pending");
    }
    if (!s.gpuCapture) {
        return Fail(ErrorCode::UnsupportedPlatform, "hardware GPU capture source required");
    }
    const CaptureSource src = s.gpuCapture->Source();
    if (!IsHardwareGpuSource(src)) {
        return Fail(ErrorCode::UnsupportedPlatform, "software capture source rejected for GPU capture");
    }
    if (!s.gpuCapture->SupportsReadback()) {
        return Fail(ErrorCode::UnsupportedPlatform, "GPU readback unsupported");
    }
    const uint64_t epoch = s.gpuCapture->DeviceEpoch();
    if (!epoch) {
        return Fail(ErrorCode::DeviceLost, "invalid zero GPU device epoch");
    }
    ViewState view{};
    uint64_t stateHash = 0;
    uint64_t worldKey = s.info.worldKey;
    uint64_t currentTick = s.info.currentTick;
    uint64_t inputSeq = s.lastSequence;
    if (s.worldSource != nullptr) {
        const WorldSnapshotView wv = s.worldSource->QueryWorld();
        if (presentedFrameId && !wv.worldKey) {
            return Fail(ErrorCode::CrossContext, "presented frame has no world identity");
        }
        worldKey = wv.worldKey ? wv.worldKey : s.info.worldKey;
        currentTick = wv.tick;
        stateHash = wv.stateHash;
        inputSeq = wv.inputLastSequence;
        s.info.worldKey = worldKey;
        s.info.currentTick = currentTick;
        s.revision = wv.revision ? wv.revision : s.revision;
        view = ViewState{currentTick, s.revision, 0, 0, true};
    } else {
        view = s.View();
        stateHash = s.Hash();
    }
    uint64_t domVersion = 0;
    uint64_t metricsRev = 0;
    FrozenLayout candidateDom{};
    if (s.dom) {
        const Layout l = s.dom->Query(view);
        domVersion = l.layoutRevision;
        metricsRev = l.metricsRevision;
        if (!CopyFrozenLayout(m_alloc, l, candidateDom)) {
            ++m_failedCaptures;
            return Fail(ErrorCode::OutOfMemory, "frozen DOM snapshot");
        }
    }
    // Re-reading a presentation cannot relabel the same pixels as another simulation or UI.
    // Keep the identity from submission, including when the first readback later fails.
    const auto& prior = s.submitted;
    if (presentedFrameId && epoch == prior.deviceEpoch) {
        if (presentedFrameId < prior.frameId) {
            return Fail(ErrorCode::VersionMismatch, "older GPU presentation");
        }
        if (presentedFrameId == prior.frameId) {
            if (r.sessionId != prior.sessionId || r.worldEpoch != prior.worldEpoch || worldKey != prior.worldKey) {
                return Fail(ErrorCode::CrossContext, "GPU presentation owner changed");
            }
            if (currentTick != prior.tick || inputSeq != prior.inputSeq || domVersion != prior.domVersion ||
                metricsRev != prior.metricsRevision || stateHash != prior.stateHash || src != prior.source) {
                return Fail(ErrorCode::VersionMismatch, "GPU presentation state changed");
            }
        }
    }
    const uint64_t beforeFrame = s.gpuCapture->LastSubmittedFrameId();
    const GpuCaptureRequest req{
        r.requestId,
        s.info.sessionId,
        s.info.worldEpoch,
        worldKey,
        s.info.bundleDigest,
        inputSeq,
        currentTick,
        domVersion,
        metricsRev,
        epoch,
        maxWidth,
        view,
        stateHash,
        m_buildId[0] ? StringView(m_buildId) : StringView{},
    };
    const uint64_t t0 = NowNs();
    auto submit = s.gpuCapture->SubmitGpuCapture(req);
    const uint64_t t1 = NowNs();
    if (!submit) {
        ++m_failedCaptures;
        return submit.GetError();
    }
    const uint64_t afterFrame = s.gpuCapture->LastSubmittedFrameId();
    // A recreated device can restart its frame counter. Track the last completed
    // GPU frame epoch on LocalProbe so even world resets cannot reuse same-epoch frames.
    const bool presented = presentedFrameId != 0u;
    const bool stale = presented
        ? afterFrame != presentedFrameId || (epoch == s.completedGpuEpoch && afterFrame < m_lastGpuFrameId)
        : afterFrame <= beforeFrame || (epoch == s.completedGpuEpoch && afterFrame <= m_lastGpuFrameId);
    if (!afterFrame || stale) {
        s.gpuCapture->CancelGpuCapture(r.requestId);
        ++m_failedCaptures;
        if (presented) {
            return Fail(ErrorCode::VersionMismatch, "GPU capture does not match the presented frame");
        }
        return Fail(ErrorCode::InvalidState, "GPU capture did not advance submitted frameId");
    }
    s.deviceEpoch = epoch;
    s.captureSessionId = s.info.sessionId;
    s.captureWorldEpoch = s.info.worldEpoch;
    s.captureWorldKey = worldKey;
    s.captureBundleDigest = s.info.bundleDigest;
    s.captureTick = currentTick;
    s.captureInputSeq = inputSeq;
    s.captureDomVersion = domVersion;
    s.captureMetricsRev = metricsRev;
    s.captureStateHash = stateHash;
    s.submitted = State::Submission{epoch, afterFrame, r.sessionId, r.worldEpoch, worldKey, currentTick,
                                    inputSeq, domVersion, metricsRev, stateHash, src};
    s.captureSubmittedFrameId = afterFrame;
    s.captureSubmitEndNs = t0 && t1 >= t0 ? t1 : 0u;
    s.captureSubmitDurationNs = s.captureSubmitEndNs ? t1 - t0 : 0u;
    s.captureSource = src;
    s.captureIsGpu = true;
    s.capturePresented = presented;
    s.captureFrozenDom = std::move(candidateDom);
    s.width = maxWidth;
    s.polls = 0;
    s.capture = r.requestId;
    return s.capture;
}
Result<uint64_t> LocalProbe::CapturePresentedFrameGpu(Request r, unsigned maxWidth, uint64_t presentedFrameId) {
    auto err = Check(r, Capture);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    if (!presentedFrameId || !m_state->worldSource) {
        return Fail(ErrorCode::InvalidState, "presented GPU capture requires a current runtime world and frame");
    }
    return SubmitGpuLocked(r, maxWidth, presentedFrameId);
}
Result<uint64_t> LocalProbe::CaptureFrameGpu(Request r, unsigned maxWidth) {
    auto err = Check(r, Capture);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    return SubmitGpuLocked(r, maxWidth);
}
Result<uint64_t> LocalProbe::CaptureFramePng(Request r, unsigned maxWidth) {
    auto err = Check(r, Capture);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.gpuCapture && !s.pixels) {
        return SubmitGpuLocked(r, maxWidth);
    }
    if (!s.pixels) {
        return Fail(ErrorCode::UnsupportedPlatform, "capture backend missing");
    }
    if (!maxWidth || maxWidth > kMaxCaptureDimension) {
        return Fail(ErrorCode::InvalidArgument, "capture width");
    }
    if (s.capture) {
        return Fail(ErrorCode::InvalidState, "capture pending");
    }
    const uint64_t epoch = s.pixels->Epoch();
    if (!epoch) {
        ++m_failedCaptures;
        return Fail(ErrorCode::DeviceLost, "invalid zero device epoch");
    }
    ViewState view{};
    uint64_t stateHash = 0;
    uint64_t worldKey = s.info.worldKey;
    uint64_t currentTick = s.info.currentTick;
    uint64_t inputSeq = s.lastSequence;
    if (s.worldSource != nullptr) {
        const WorldSnapshotView wv = s.worldSource->QueryWorld();
        worldKey = wv.worldKey ? wv.worldKey : s.info.worldKey;
        currentTick = wv.tick;
        stateHash = wv.stateHash;
        inputSeq = wv.inputLastSequence;
        s.info.worldKey = worldKey;
        s.info.currentTick = currentTick;
        s.revision = wv.revision ? wv.revision : s.revision;
        view = ViewState{currentTick, s.revision, 0, 0, true};
    } else {
        view = s.View();
        stateHash = s.Hash();
    }
    uint64_t domVersion = 0;
    uint64_t metricsRev = 0;
    FrozenLayout candidateDom{};
    if (s.dom) {
        const Layout l = s.dom->Query(view);
        domVersion = l.layoutRevision;
        metricsRev = l.metricsRevision;
        if (!CopyFrozenLayout(m_alloc, l, candidateDom)) {
            ++m_failedCaptures;
            return Fail(ErrorCode::OutOfMemory, "frozen DOM snapshot");
        }
    }
    const uint64_t t0 = NowNs();
    auto submit = s.pixels->Submit(r.requestId, view, maxWidth);
    const uint64_t t1 = NowNs();
    if (!submit) {
        ++m_failedCaptures;
        return submit.GetError();
    }
    s.deviceEpoch = epoch;
    s.captureSessionId = s.info.sessionId;
    s.captureWorldEpoch = s.info.worldEpoch;
    s.captureWorldKey = worldKey;
    s.captureBundleDigest = s.info.bundleDigest;
    s.captureTick = currentTick;
    s.captureInputSeq = inputSeq;
    s.captureDomVersion = domVersion;
    s.captureMetricsRev = metricsRev;
    s.captureStateHash = stateHash;
    s.captureSubmittedFrameId = 0;
    s.captureSubmitEndNs = t0 && t1 >= t0 ? t1 : 0u;
    s.captureSubmitDurationNs = s.captureSubmitEndNs ? t1 - t0 : 0u;
    s.captureSource = CaptureSource::SoftwareOffscreen;
    s.captureIsGpu = false;
    s.captureFrozenDom = std::move(candidateDom);
    s.width = maxWidth;
    s.polls = 0;
    s.capture = r.requestId;
    return s.capture;
}
Result<Frame> LocalProbe::CompleteGpuLocked(Request r) {
    auto& s = *m_state;
    if (!s.captureIsGpu || !s.gpuCapture) {
        return Fail(ErrorCode::UnsupportedPlatform, "active capture is not hardware GPU");
    }
    const uint64_t currentEpoch = s.gpuCapture->DeviceEpoch();
    if (!currentEpoch || currentEpoch != s.deviceEpoch || ++s.polls > kMaxReadbackPolls) {
        const bool timedOut = s.polls > kMaxReadbackPolls;
        s.gpuCapture->CancelGpuCapture(s.capture);
        s.ClearCapture();
        if (timedOut) {
            ++m_canceledCaptures;
        } else {
            ++m_failedCaptures;
        }
        return Fail(timedOut ? ErrorCode::Canceled : ErrorCode::DeviceLost, "GPU readback expired or device lost");
    }
    auto read = s.gpuCapture->PollGpuCapture(s.capture);
    if (!read && read.GetError().code == ErrorCode::InvalidState) {
        return read.GetError();
    }
    const uint32_t pollsTaken = s.polls;
    const uint64_t submitEndNs = s.captureSubmitEndNs;
    const uint64_t submitDurationNs = s.captureSubmitDurationNs;
    const uint64_t stateHash = s.captureStateHash;
    const uint64_t expectedFrameId = s.captureSubmittedFrameId;
    const bool presented = s.capturePresented;
    const CaptureSource expectedSource = s.captureSource;
    FrozenLayout frozenDom = std::move(s.captureFrozenDom);
    s.ClearCapture();
    if (!read) {
        ++m_failedCaptures;
        return read.GetError();
    }
    const Pixels p = read.Value();
    if (!p.deviceEpoch || p.deviceEpoch != s.deviceEpoch || s.gpuCapture->DeviceEpoch() != s.deviceEpoch) {
        ++m_failedCaptures;
        return Fail(ErrorCode::DeviceLost, "stale GPU device epoch");
    }
    if (!p.gpuReadback || !IsHardwareGpuSource(p.source) || p.source != expectedSource) {
        ++m_failedCaptures;
        return Fail(ErrorCode::UnsupportedPlatform, "software or spoofed GPU capture rejected");
    }
    if (p.sessionId != s.captureSessionId || p.worldEpoch != s.captureWorldEpoch) {
        ++m_failedCaptures;
        return Fail(ErrorCode::CrossContext, "cross-session or cross-epoch GPU frame rejected");
    }
    if (!p.frameId || p.frameId != expectedFrameId ||
        (p.deviceEpoch == s.completedGpuEpoch &&
         (presented ? p.frameId < m_lastGpuFrameId : p.frameId <= m_lastGpuFrameId))) {
        ++m_failedCaptures;
        return Fail(ErrorCode::VersionMismatch, "GPU submitted frameId mismatch");
    }
    if (p.tick != s.captureTick || p.inputSeq != s.captureInputSeq || p.domVersion != s.captureDomVersion) {
        ++m_failedCaptures;
        return Fail(ErrorCode::VersionMismatch, "GPU capture correlation mismatch");
    }
    if (!p.width || !p.height || p.width > s.width || p.height > kMaxCaptureDimension || p.rgba.IsEmpty()) {
        ++m_failedCaptures;
        return Fail(ErrorCode::InvalidArgument, "missing or invalid GPU readback pixels");
    }
    const uint64_t tReady = NowNs();
    auto png = detail::Png(m_alloc, p);
    const uint64_t tEncoded = NowNs();
    if (!png) {
        ++m_failedCaptures;
        return png.GetError();
    }
    const uint64_t srcBytes = static_cast<uint64_t>(p.width) * static_cast<uint64_t>(p.height) * 4ull;
    const uint64_t pngBytes = static_cast<uint64_t>(png.Value().Size());
    const uint64_t stagingBytes = p.stagingBytes ? p.stagingBytes : srcBytes;
    const uint64_t peakBytes = srcBytes + pngBytes + stagingBytes;
    CaptureMetrics metrics{};
    metrics.sourceWidth = p.width;
    metrics.sourceHeight = p.height;
    metrics.sourcePixelBytes = srcBytes;
    metrics.pngOutputBytes = pngBytes;
    metrics.deviceStagingBytes = stagingBytes;
    metrics.peakObservationBytes = peakBytes;
    metrics.pollCount = pollsTaken;
    metrics.timingsAvailable = submitEndNs != 0 && tReady >= submitEndNs && tEncoded >= tReady;
    if (metrics.timingsAvailable) {
        metrics.submitDurationNs = submitDurationNs;
        metrics.waitDurationNs = tReady - submitEndNs;
        metrics.encodeDurationNs = tEncoded - tReady;
    }

    m_lastGpuFrameId = p.frameId;
    s.completedGpuEpoch = p.deviceEpoch;
    ++m_completedCaptures;
    if (peakBytes > m_peakObservationBytes) {
        m_peakObservationBytes = peakBytes;
    }
    m_lastCompletedMetrics = metrics;

    Frame out{};
    out.taskId = r.requestId;
    out.frameId = p.frameId;
    out.tick = p.tick;
    out.deviceEpoch = p.deviceEpoch;
    out.png = std::move(png.Value());
    out.source = p.source;
    out.gpuReadback = true;
    out.sessionId = s.captureSessionId;
    out.worldEpoch = s.captureWorldEpoch;
    out.worldKey = s.captureWorldKey;
    out.bundleDigest = s.captureBundleDigest;
    out.inputSeq = s.captureInputSeq;
    out.domVersion = s.captureDomVersion;
    out.metricsRevision = s.captureMetricsRev;
    out.stateHash = stateHash;
    CopyBoundedText(out.buildId, sizeof(out.buildId), m_buildId[0] ? StringView(m_buildId) : StringView{});
    out.frozenDom = std::move(frozenDom);
    out.metrics = metrics;
    return out;
}
Result<Frame> LocalProbe::CompleteGpuFrame(Request r) {
    auto info = Info();
    if (!m_state || m_busy || info.sessionId != r.sessionId || info.worldEpoch != r.worldEpoch || !r.requestId ||
        r.requestId != m_state->capture) {
        return Fail(ErrorCode::InvalidHandle, "GPU capture ticket");
    }
    Guard lock(m_busy);
    return CompleteGpuLocked(r);
}
Result<Frame> LocalProbe::CompleteFrame(Request r) {
    auto info = Info();
    if (!m_state || m_busy || info.sessionId != r.sessionId || info.worldEpoch != r.worldEpoch || !r.requestId ||
        r.requestId != m_state->capture) {
        return Fail(ErrorCode::InvalidHandle, "capture ticket");
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.captureIsGpu) {
        return CompleteGpuLocked(r);
    }
    const uint64_t currentEpoch = s.pixels->Epoch();
    if (!currentEpoch || s.deviceEpoch != currentEpoch || ++s.polls > kMaxReadbackPolls) {
        const bool timedOut = s.polls > kMaxReadbackPolls;
        s.pixels->Cancel(s.capture);
        s.ClearCapture();
        if (timedOut) {
            ++m_canceledCaptures;
        } else {
            ++m_failedCaptures;
        }
        return Fail(timedOut ? ErrorCode::Canceled : ErrorCode::DeviceLost, "readback expired");
    }
    auto read = s.pixels->Poll(s.capture);
    if (!read && read.GetError().code == ErrorCode::InvalidState) {
        return read.GetError();
    }
    const uint32_t pollsTaken = s.polls;
    const uint64_t submitEndNs = s.captureSubmitEndNs;
    const uint64_t submitDurationNs = s.captureSubmitDurationNs;
    const uint64_t stateHash = s.captureStateHash;
    FrozenLayout frozenDom = std::move(s.captureFrozenDom);
    s.ClearCapture();
    if (!read) {
        ++m_failedCaptures;
        return read.GetError();
    }
    auto p = read.Value();
    if (p.gpuReadback || IsHardwareGpuSource(p.source)) {
        ++m_failedCaptures;
        return Fail(ErrorCode::UnsupportedPlatform, "software readback cannot claim hardware GPU");
    }
    if ((p.sessionId && p.sessionId != s.captureSessionId) || (p.worldEpoch && p.worldEpoch != s.captureWorldEpoch)) {
        ++m_failedCaptures;
        return Fail(ErrorCode::CrossContext, "cross-session or cross-epoch software frame rejected");
    }
    if (!p.frameId || !p.deviceEpoch || p.deviceEpoch != s.deviceEpoch || s.pixels->Epoch() != s.deviceEpoch ||
        p.tick != s.captureTick || p.width > s.width ||
        (p.deviceEpoch == m_lastSwEpoch && p.frameId <= m_lastSwFrameId)) {
        ++m_failedCaptures;
        return Fail(ErrorCode::VersionMismatch, "frame identity");
    }
    const uint64_t tReady = NowNs();
    auto png = detail::Png(m_alloc, p);
    const uint64_t tEncoded = NowNs();
    if (!png) {
        ++m_failedCaptures;
        return png.GetError();
    }
    const uint64_t srcBytes = static_cast<uint64_t>(p.width) * static_cast<uint64_t>(p.height) * 4ull;
    const uint64_t pngBytes = static_cast<uint64_t>(png.Value().Size());
    const uint64_t stagingBytes = p.stagingBytes;
    const uint64_t peakBytes = srcBytes + pngBytes + stagingBytes;
    CaptureMetrics metrics{};
    metrics.sourceWidth = p.width;
    metrics.sourceHeight = p.height;
    metrics.sourcePixelBytes = srcBytes;
    metrics.pngOutputBytes = pngBytes;
    metrics.deviceStagingBytes = stagingBytes;
    metrics.peakObservationBytes = peakBytes;
    metrics.pollCount = pollsTaken;
    metrics.timingsAvailable = submitEndNs != 0 && tReady >= submitEndNs && tEncoded >= tReady;
    if (metrics.timingsAvailable) {
        metrics.submitDurationNs = submitDurationNs;
        metrics.waitDurationNs = tReady - submitEndNs;
        metrics.encodeDurationNs = tEncoded - tReady;
    }

    m_lastSwFrameId = p.frameId;
    m_lastSwEpoch = p.deviceEpoch;
    ++m_completedCaptures;
    if (peakBytes > m_peakObservationBytes) {
        m_peakObservationBytes = peakBytes;
    }
    m_lastCompletedMetrics = metrics;

    Frame out{};
    out.taskId = r.requestId;
    out.frameId = p.frameId;
    out.tick = p.tick;
    out.deviceEpoch = p.deviceEpoch;
    out.png = std::move(png.Value());
    out.source = CaptureSource::SoftwareOffscreen;
    out.gpuReadback = false;
    out.sessionId = s.captureSessionId;
    out.worldEpoch = s.captureWorldEpoch;
    out.worldKey = s.captureWorldKey;
    out.bundleDigest = s.captureBundleDigest;
    out.inputSeq = s.captureInputSeq;
    out.domVersion = s.captureDomVersion;
    out.metricsRevision = s.captureMetricsRev;
    out.stateHash = stateHash;
    CopyBoundedText(out.buildId, sizeof(out.buildId), m_buildId[0] ? StringView(m_buildId) : StringView{});
    out.frozenDom = std::move(frozenDom);
    out.metrics = metrics;
    return out;
}
Result<ReloadReport> LocalProbe::HotReload(Request r, uint64_t baseline, Span<const FileUpdate> files) {
    auto err = Check(r, Reload);
    if (!err.IsOk()) {
        return err;
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.worldSource != nullptr || s.world == nullptr) {
        return Fail(ErrorCode::UnsupportedPlatform, "external world source is read-only");
    }
    if (s.patch.id) {
        return Fail(ErrorCode::InvalidState, "pending patch");
    }
    if (s.info.bundleDigest != baseline) {
        return Fail(ErrorCode::VersionMismatch, "baseline");
    }
    s.scratchPatch = s.active;
    s.scratchPatch.script = false;
    s.scratchPatch.digest = baseline;
    s.scratchReport = detail::Validate(files, s.scratchPatch, s.language, s.info.worldKey);
    if (!s.scratchReport.ok) {
        return Fail(s.scratchReport.diagnostics[0].code, "patch rejected");
    }
    s.scratchPatch.id = r.requestId;
    s.patch = s.scratchPatch;
    return ReloadReport{s.patch.id};
}
Result<ReloadReport> LocalProbe::CommitBoundary(Request r) {
    auto info = Info();
    if (!m_state || m_busy || info.sessionId != r.sessionId || info.worldEpoch != r.worldEpoch || !r.requestId ||
        r.requestId != m_state->patch.id) {
        return Fail(ErrorCode::InvalidHandle, "reload ticket");
    }
    Guard lock(m_busy);
    auto& s = *m_state;
    if (s.worldSource != nullptr || s.world == nullptr) {
        return Fail(ErrorCode::UnsupportedPlatform, "external world source is read-only");
    }
    if (s.timeline.FailedTick() || !s.world->CanReplace()) {
        return Fail(ErrorCode::InvalidState, "not a boundary");
    }
    auto& p = s.patch;
    p.id = 0;
    if (!s.Alive()) {
        return Fail(ErrorCode::InvalidHandle, "patch owner expired");
    }
    if (p.script) {
        script::ScriptDiagnostic diag{};
        auto loaded = s.group->Load(detail::Asset(s.language, p.source), diag);
        if (!loaded) {
            return loaded.GetError();
        }
    }
    s.active = p;
    s.info.bundleDigest = p.digest;
    ++s.revision;
    return ReloadReport{r.requestId, true, unsigned(p.script), unsigned(p.script)};
}
} // namespace nova::probe
#endif // !NOVA_SHIPPING
