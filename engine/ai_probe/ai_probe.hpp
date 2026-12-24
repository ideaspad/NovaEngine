#pragma once
#include <scripting.hpp>

namespace nova::diag {
class StructuredLogger;
class FailureCaptureBuffer;
struct CrashMarkerRecord;
struct PlatformExitEvidence;
class DiagnosticsServer;
class FrameProfiler;
class TelemetryCollector;
} // namespace nova::diag

namespace nova::probe {
enum class BuildProfile { Development, Shipping };
enum Capability : uint32_t {
    Compile = 1,
    Step = 2,
    Inspect = 4,
    Inject = 8,
    Capture = 16,
    Reload = 32,
    Reset = 64,
    Dom = 128
};
inline constexpr unsigned kAll = 255, kMaxTicksPerRequest = 600, kMaxFiles = 4, kMaxBytes = 4096,
                          kDefaultCaptureWidth = 720, kMaxCaptureDimension = 4096, kMaxReadbackPolls = 120,
                          kMaxQueuedInputs = 64, kMaxBuildIdLength = 63;
using ClockNsFn = uint64_t (*)(void* user) noexcept;
struct Session {
    uint32_t protocolVersion = 1;
    BuildProfile buildProfile = BuildProfile::Development;
    uint32_t capabilities = kAll;
    uint64_t sessionId = 0, worldEpoch = 0;
    WorldKey worldKey = 0;
    uint64_t bundleDigest = 0, currentTick = 0;
    char buildId[kMaxBuildIdLength + 1]{};
};
struct Request {
    uint64_t sessionId = 0, worldEpoch = 0, requestId = 0;
};
struct FileUpdate {
    StringView virtualPath, content;
};
struct Diagnostic {
    char file[128]{};
    unsigned line = 1, column = 1;
    ErrorCode code{};
    char message[384]{};
};
struct CompileCheckReport {
    bool ok = false;
    unsigned count = 0;
    Diagnostic diagnostics[kMaxFiles]{};
};
struct StepReport {
    uint64_t startTick = 0, endTick = 0;
    bool ok = false;
    unsigned nanDetections = 0, scriptExceptions = 0, capacityOverflows = 0, assertionFailures = 0;
    uint64_t stateHash = 0;
    Error error{};
};
enum class Action { Hit, Click };
struct Injection {
    uint64_t targetTick = 0;
    Action action = Action::Hit;
    int x = 0, y = 0;
};
struct ReloadReport {
    uint64_t taskId = 0;
    bool committed = false;
    unsigned migratedInstances = 0, preservedFields = 0;
};
struct ViewState {
    uint64_t tick = 0, revision = 1;
    int score = 0, left = 2;
    bool bindScore = true;
};
struct Element {
    StringView id{}, tag{}, text{};
    int x = 0, y = 0, w = 0, h = 0;
    bool visible = false, clickable = false;
};
struct Layout {
    unsigned width = 0, height = 0;
    uint64_t metricsRevision = 0, layoutRevision = 0;
    Span<const Element> elements{};
};
// Owned submit-time DOM snapshot copied out of borrowed Presentation::Query views.
struct FrozenElement {
    char id[64]{};
    char tag[32]{};
    char text[128]{};
    int x = 0, y = 0, w = 0, h = 0;
    bool visible = false;
    bool clickable = false;
};
struct FrozenLayout {
    bool valid = false;
    unsigned width = 0, height = 0;
    uint64_t metricsRevision = 0, layoutRevision = 0;
    Array<FrozenElement> elements{};
};
struct CaptureMetrics {
    unsigned sourceWidth = 0;
    unsigned sourceHeight = 0;
    uint64_t sourcePixelBytes = 0;
    uint64_t pngOutputBytes = 0;
    uint64_t deviceStagingBytes = 0;
    uint64_t peakObservationBytes = 0;
    uint32_t pollCount = 0;
    bool timingsAvailable = false;
    uint64_t submitDurationNs = 0;
    uint64_t waitDurationNs = 0;
    uint64_t encodeDurationNs = 0;
};
struct ObservationStats {
    uint32_t inFlightCaptures = 0;
    uint64_t completedCaptures = 0;
    uint64_t canceledCaptures = 0;
    uint64_t failedCaptures = 0;
    uint64_t peakObservationBytes = 0;
    CaptureMetrics lastCompleted{};
};
struct DiagnosticsSources {
    const diag::StructuredLogger* logger = nullptr;
    const diag::FailureCaptureBuffer* failureCapture = nullptr;
    const diag::CrashMarkerRecord* crashMarker = nullptr;
    const diag::PlatformExitEvidence* exitEvidence = nullptr;
    const diag::DiagnosticsServer* metricsServer = nullptr;
    const diag::FrameProfiler* frameProfiler = nullptr;
    const diag::TelemetryCollector* telemetryCollector = nullptr;
};
enum class CaptureSource : uint8_t {
    None = 0,
    SoftwareOffscreen = 1,
    GpuVulkan = 2,
    GpuWebGL2 = 3,
    GpuMetal = 4,
    GpuD3D12 = 5,
    GpuGles3 = 6,
};
inline constexpr bool IsHardwareGpuSource(CaptureSource source) noexcept {
    return source == CaptureSource::GpuVulkan || source == CaptureSource::GpuWebGL2 ||
           source == CaptureSource::GpuMetal || source == CaptureSource::GpuD3D12 ||
           source == CaptureSource::GpuGles3;
}
inline constexpr StringView CaptureSourceName(CaptureSource source) noexcept {
    switch (source) {
        case CaptureSource::SoftwareOffscreen:
            return "software_offscreen";
        case CaptureSource::GpuVulkan:
            return "gpu_vulkan";
        case CaptureSource::GpuWebGL2:
            return "gpu_webgl2";
        case CaptureSource::GpuMetal:
            return "gpu_metal";
        case CaptureSource::GpuD3D12:
            return "gpu_d3d12";
        case CaptureSource::GpuGles3:
            return "gpu_gles3";
        case CaptureSource::None:
        default:
            return "none";
    }
}
struct Pixels {
    uint64_t frameId = 0, tick = 0, deviceEpoch = 0;
    unsigned width = 0, height = 0;
    Span<const uint8_t> rgba{};
    CaptureSource source = CaptureSource::SoftwareOffscreen;
    bool gpuReadback = false;
    uint64_t sessionId = 0;
    uint64_t worldEpoch = 0;
    uint64_t inputSeq = 0;
    uint64_t domVersion = 0;
    uint64_t stagingBytes = 0;
};
struct Frame {
    uint64_t taskId = 0, frameId = 0, tick = 0, deviceEpoch = 0;
    Array<uint8_t> png;
    CaptureSource source = CaptureSource::SoftwareOffscreen;
    bool gpuReadback = false;
    uint64_t sessionId = 0;
    uint64_t worldEpoch = 0;
    uint64_t worldKey = 0;
    uint64_t bundleDigest = 0;
    uint64_t inputSeq = 0;
    uint64_t domVersion = 0;
    uint64_t metricsRevision = 0;
    uint64_t stateHash = 0;
    char buildId[kMaxBuildIdLength + 1]{};
    FrozenLayout frozenDom{};
    CaptureMetrics metrics{};
};
struct GpuCaptureRequest {
    uint64_t taskId = 0;
    uint64_t sessionId = 0;
    uint64_t worldEpoch = 0;
    uint64_t worldKey = 0;
    uint64_t bundleDigest = 0;
    uint64_t inputSeq = 0;
    uint64_t simTick = 0;
    uint64_t domVersion = 0;
    uint64_t metricsRevision = 0;
    uint64_t expectedDeviceEpoch = 0;
    unsigned maxWidth = 720;
    ViewState view{};
    uint64_t stateHash = 0;
    StringView buildId{};
};
// Borrowed providers outlive the probe. Query spans survive until the next call.
// Readback may return InvalidState while pending. Cancel releases an outstanding job.
struct Presentation {
    virtual ~Presentation() = default;
    virtual Layout Query(ViewState) = 0;
};
struct Readback {
    virtual ~Readback() = default;
    virtual uint64_t Epoch() const = 0;
    virtual Result<void> Submit(uint64_t taskId, ViewState, unsigned maxWidth) = 0;
    virtual Result<Pixels> Poll(uint64_t taskId) = 0;
    virtual void Cancel(uint64_t taskId) = 0;
};
// Real hardware GPU readback callback interface (PROBE-08).
// Rejects software rasterization, stale device epochs, missing readback, and cross-session splicing.
struct GpuCaptureSource {
    virtual ~GpuCaptureSource() = default;
    virtual CaptureSource Source() const noexcept = 0;
    virtual bool SupportsReadback() const noexcept = 0;
    virtual uint64_t DeviceEpoch() const noexcept = 0;
    virtual uint64_t LastSubmittedFrameId() const noexcept = 0;
    virtual Result<void> SubmitGpuCapture(const GpuCaptureRequest&) = 0;
    virtual Result<Pixels> PollGpuCapture(uint64_t taskId) = 0;
    virtual void CancelGpuCapture(uint64_t taskId) noexcept = 0;
};
struct WorldStateSource;

struct Config {
    uint64_t sessionId = 0, bundleDigest = 0;
    BuildProfile profile = BuildProfile::Development;
    unsigned protocolVersion = 1, permissions = kAll;
    bool local = true;
    Presentation* dom = nullptr;
    Readback* pixels = nullptr;
    script::IScriptLanguage* language = nullptr;
    GpuCaptureSource* gpuCapture = nullptr;
    StringView buildId{};
    DiagnosticsSources diagnostics{};
    ClockNsFn clockNs = nullptr;
    void* clockUser = nullptr;
    WorldStateSource* worldSource = nullptr;
};
struct IAIProbe {
    virtual ~IAIProbe() = default;
    virtual CompileCheckReport CompileCheck(Request, Span<const FileUpdate>) = 0;
    virtual StepReport StepHeadless(Request, unsigned ticks, Optional<double> expectedFixedDt = {}) = 0;
    virtual Result<String> InspectSceneJson(Request) = 0;
    virtual Result<void> InjectInput(Request, Span<const Injection>) = 0;
    virtual Result<uint64_t> CaptureFramePng(Request, unsigned maxWidth = 720) = 0;
    virtual Result<uint64_t> CaptureFrameGpu(Request, unsigned maxWidth = 720) {
        (void)maxWidth;
        return Error{ErrorCode::UnsupportedPlatform, "Probe", "GPU capture unsupported"};
    }
    virtual Result<ReloadReport> HotReload(Request, uint64_t baseline, Span<const FileUpdate>) = 0;
    virtual Result<void> ResetWithSeed(Request, uint64_t seed) = 0;
};
// Owner-thread control pump. Request IDs increase across resets. Task completion
// is correlated with the acceptance envelope, and never advances the timeline.
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
enum class ObservedValueKind : uint8_t {
    Null = 0,
    Int64 = 1,
    Double = 2,
    Bool = 3,
    Text = 4,
};

struct ObservedField {
    StringView name{};
    ObservedValueKind kind = ObservedValueKind::Null;
    int64_t intValue = 0;
    double doubleValue = 0.0;
    bool boolValue = false;
    StringView textValue{};

    static constexpr ObservedField Null(StringView key) noexcept {
        ObservedField f{};
        f.name = key;
        f.kind = ObservedValueKind::Null;
        return f;
    }
    static constexpr ObservedField Int(StringView key, int64_t v) noexcept {
        ObservedField f{};
        f.name = key;
        f.kind = ObservedValueKind::Int64;
        f.intValue = v;
        return f;
    }
    static constexpr ObservedField Number(StringView key, double v) noexcept {
        ObservedField f{};
        f.name = key;
        f.kind = ObservedValueKind::Double;
        f.doubleValue = v;
        return f;
    }
    static constexpr ObservedField Bool(StringView key, bool v) noexcept {
        ObservedField f{};
        f.name = key;
        f.kind = ObservedValueKind::Bool;
        f.boolValue = v;
        return f;
    }
    static constexpr ObservedField Text(StringView key, StringView v) noexcept {
        ObservedField f{};
        f.name = key;
        f.kind = ObservedValueKind::Text;
        f.textValue = v;
        return f;
    }
};

struct ObservedEntity {
    uint64_t handle = 0;
    StringView name{};
    StringView tag{};
    double posX = 0.0;
    double posY = 0.0;
    bool hasAabb = false;
    double aabbMinX = 0.0;
    double aabbMinY = 0.0;
    double aabbMaxX = 0.0;
    double aabbMaxY = 0.0;
    Span<const ObservedField> observed{};
};

struct RuntimeStatsSnapshot {
    uint32_t aliveEntities = 0;
    Optional<uint32_t> drawCalls{};
    Optional<uint32_t> batchBreaks{};
    Optional<double> cpuFrameMs{};
    Optional<uint64_t> scriptHeapBytes{};
    Optional<uint32_t> deferredOverflowCount{};
    Optional<double> droppedBacklogSeconds{};
};

struct WorldSnapshotView {
    uint64_t tick = 0;
    uint64_t worldKey = 0;
    uint64_t stateHash = 0;
    uint64_t revision = 1;
    uint64_t inputAccepted = 0;
    uint64_t inputConsumed = 0;
    uint64_t inputLastSequence = 0;
    StringView lastHitElementId{};
    RuntimeStatsSnapshot stats{};
    Span<const ObservedEntity> entities{};
    bool entitiesComplete = true;
    bool inputAvailable = true;
};

// Generic runtime/world inspection provider (non-Shipping only).
// Borrowed provider outlives LocalProbe; returned spans remain valid until the next QueryWorld() call.
struct WorldStateSource {
    virtual ~WorldStateSource() = default;
    virtual WorldSnapshotView QueryWorld() = 0;
};

class LocalProbe final : public IAIProbe {
public:
    LocalProbe();
    ~LocalProbe() override;
    LocalProbe(const LocalProbe&) = delete;
    LocalProbe& operator=(const LocalProbe&) = delete;
    Result<Session> Open(AllocatorContext, Config, uint64_t seed);
    Result<void> Close();
    Session Info() const;
    ObservationStats Stats() const;
    CompileCheckReport CompileCheck(Request, Span<const FileUpdate>) override;
    StepReport StepHeadless(Request, unsigned, Optional<double> = {}) override;
    Result<String> InspectSceneJson(Request) override;
    Result<void> InjectInput(Request, Span<const Injection>) override;
    Result<uint64_t> CaptureFramePng(Request, unsigned = 720) override;
    Result<uint64_t> CaptureFrameGpu(Request, unsigned = 720) override;
    // The runtime owner supplies the identity of an existing committed presentation.
    // A second request can read that frame again. It must not allocate a new frame ID.
    Result<uint64_t> CapturePresentedFrameGpu(Request, unsigned maxWidth, uint64_t presentedFrameId);
    // Zero means no current presentation. Inspection itself must not advance the frame.
    Result<String> InspectPresentedSceneJson(Request, uint64_t presentedFrameId);
    Result<Frame> CompleteFrame(Request ticket);
    Result<Frame> CompleteGpuFrame(Request ticket);
    Result<ReloadReport> HotReload(Request, uint64_t baseline, Span<const FileUpdate>) override;
    Result<ReloadReport> CommitBoundary(Request ticket);
    Result<void> ResetWithSeed(Request, uint64_t seed) override;
    void SetTelemetryCollector(const diag::TelemetryCollector* collector) noexcept;
    EntityRef Player() const;
    Result<void> Destroy(Request, EntityRef);

private:
    struct State;
    Result<void> Rebuild(uint64_t);
    Error Check(Request, Capability);
    Result<String> InspectSceneImpl(Request, const uint64_t* presentedFrameId);
    Result<uint64_t> SubmitGpuLocked(Request, unsigned, uint64_t presentedFrameId = 0);
    Result<Frame> CompleteGpuLocked(Request);
    uint64_t NowNs() const noexcept;
    Unique<State> m_state;
    AllocatorContext m_alloc{};
    Config m_config{};
    char m_buildId[kMaxBuildIdLength + 1]{};
    uint64_t m_last = 0;
    // Remains monotonic across Close/Open of this instance. Read Info() after opening.
    uint64_t m_lastWorldEpoch = 0;
    uint64_t m_lastGpuFrameId = 0;
    uint64_t m_lastSwEpoch = 0;
    uint64_t m_lastSwFrameId = 0;
    uint64_t m_completedCaptures = 0;
    uint64_t m_canceledCaptures = 0;
    uint64_t m_failedCaptures = 0;
    uint64_t m_peakObservationBytes = 0;
    CaptureMetrics m_lastCompletedMetrics{};
    bool m_busy = false;
};

#endif
inline Result<void> Negotiate(Config config) {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)config;
#else
    if (config.profile == BuildProfile::Development && config.local) {
        if (config.protocolVersion != 1) {
            return Error{ErrorCode::VersionMismatch, "Probe", "protocol version"};
        }
        if (!config.sessionId || !config.bundleDigest) {
            return Error{ErrorCode::InvalidArgument, "Probe", "missing identity"};
        }
        if (config.buildId.Data() != nullptr) {
            const size_t n = config.buildId.Size();
            if (n == 0 || n > kMaxBuildIdLength) {
                return Error{ErrorCode::InvalidArgument, "Probe", "invalid buildId"};
            }
            for (size_t i = 0; i < n; ++i) {
                const char c = config.buildId[i];
                if (c == '\0' || c == '\r' || c == '\n') {
                    return Error{ErrorCode::InvalidArgument, "Probe", "invalid buildId"};
                }
            }
        }
        return {};
    }
#endif
    return Error{ErrorCode::UnsupportedPlatform, "Probe", "local development only"};
}
} // namespace nova::probe
