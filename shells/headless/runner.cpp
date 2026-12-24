#include "runner.hpp"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace nova::headless {
namespace {
constexpr double kMaxHeadlessFixedDt = 1.0;
constexpr double kMaxHeadlessFrameDt = 3600.0;

void CopyBounded(char* dst, size_t cap, const char* src, size_t len) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src == nullptr || len == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = len < (cap - 1u) ? len : (cap - 1u);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void CopyCstrBounded(char* dst, size_t cap, const char* src) noexcept {
    CopyBounded(dst, cap, src, src != nullptr ? strlen(src) : 0u);
}

bool BoundedStrLen(const char* s, size_t cap, size_t& outLen) noexcept {
    outLen = 0u;
    if (s == nullptr || cap == 0u) {
        return false;
    }
    for (size_t i = 0u; i < cap; ++i) {
        if (s[i] == '\0') {
            outLen = i;
            return true;
        }
    }
    return false;
}

bool ParseStrictU32(StringView text, uint32_t minVal, uint32_t maxVal, uint32_t& out) noexcept {
    out = 0u;
    if (text.IsEmpty() || text.Size() > 10u) {
        return false;
    }
    uint64_t val = 0u;
    for (size_t i = 0u; i < text.Size(); ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            return false;
        }
        if (i == 0u && c == '0' && text.Size() > 1u) {
            return false;
        }
        val = val * 10u + static_cast<uint64_t>(c - '0');
        if (val > static_cast<uint64_t>(maxVal)) {
            return false;
        }
    }
    if (val < static_cast<uint64_t>(minVal)) {
        return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
}

bool ParseStrictPositiveDouble(StringView text, double maxVal, double& out) noexcept {
    out = 0.0;
    if (text.IsEmpty() || text.Size() >= 64u) {
        return false;
    }
    // Reject leading/trailing whitespace, signs other than positive digits/dot, and NaN/Inf/hex floats.
    bool sawDigit = false;
    for (size_t i = 0u; i < text.Size(); ++i) {
        const char c = text[i];
        if (c >= '0' && c <= '9') {
            sawDigit = true;
            continue;
        }
        if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
            if (i == 0u && (c == '-' || c == '+')) {
                return false;
            }
            continue;
        }
        return false;
    }
    if (!sawDigit) {
        return false;
    }
    char buf[64]{};
    memcpy(buf, text.Data(), text.Size());
    buf[text.Size()] = '\0';
    char* end = nullptr;
    const double parsed = strtod(buf, &end);
    if (end != buf + text.Size() || !isfinite(parsed) || !(parsed > 0.0) || parsed > maxVal) {
        return false;
    }
    out = parsed;
    return true;
}

struct ReportBuilder {
    char* out = nullptr;
    size_t capacity = 0u;
    size_t total = 0u;

    void AppendRaw(const char* text, size_t len) noexcept {
        if (text == nullptr || len == 0u) {
            return;
        }
        if (out != nullptr && capacity > 0u && total < capacity - 1u) {
            const size_t avail = (capacity - 1u) - total;
            const size_t copy = len < avail ? len : avail;
            memcpy(out + total, text, copy);
        }
        total += len;
    }

    void Append(const char* text) noexcept {
        if (text != nullptr) {
            AppendRaw(text, strlen(text));
        }
    }

    void AppendSanitized(const char* text, size_t maxLen) noexcept {
        if (text == nullptr || maxLen == 0u) {
            return;
        }
        for (size_t i = 0u; i < maxLen && text[i] != '\0'; ++i) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            const char safe = (c < 0x20u || c >= 0x7Fu) ? '_' : static_cast<char>(c);
            AppendRaw(&safe, 1u);
        }
    }

    void AppendU64(uint64_t v) noexcept {
        char buf[32]{};
        const int n = snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(v));
        if (n > 0) {
            AppendRaw(buf, static_cast<size_t>(n));
        }
    }

    void AppendU32(uint32_t v) noexcept {
        char buf[16]{};
        const int n = snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(v));
        if (n > 0) {
            AppendRaw(buf, static_cast<size_t>(n));
        }
    }

    void AppendI32(int32_t v) noexcept {
        char buf[16]{};
        const int n = snprintf(buf, sizeof(buf), "%d", static_cast<int>(v));
        if (n > 0) {
            AppendRaw(buf, static_cast<size_t>(n));
        }
    }

    void Finish() noexcept {
        if (out != nullptr && capacity > 0u) {
            const size_t end = total < capacity - 1u ? total : capacity - 1u;
            out[end] = '\0';
        }
    }
};

class Simulation final : public IPlugin {
public:
    Simulation(Span<const uint32_t> inputs, Span<Record> records, bool cancel)
        : m_inputs(inputs), m_records(records), m_cancel(cancel) {}
    StringView Name() const override {
        return "Simulation";
    }
    Span<const StringView> Dependencies() const override {
        return {m_deps, 1};
    }
    Result<void> Build(PluginContext& ctx) override {
        m_service = ctx.Services().Find<EventCounterPlugin>();
        if (!m_service) {
            return Error{ErrorCode::MissingDependency, "Shell", "EventCounter"};
        }
        const Result<void> result = ctx.RegisterStageSystem(Stage::FixedUpdate, "Step", {Step, this});
        if (m_cancel) {
            ctx.CancelStartup();
        }
        return result;
    }

private:
    static void Step(void* state, float) {
        Simulation& self = *static_cast<Simulation*>(state);
        if (self.m_service == nullptr || self.m_cursor >= self.m_inputs.Size() ||
            self.m_cursor >= self.m_records.Size()) {
            return;
        }
        const size_t i = self.m_cursor++;
        const uint32_t input = self.m_inputs[i];
        self.m_state = self.m_state * 33u + input + self.m_service->events;
        self.m_records[i] = {static_cast<uint64_t>(i) + uint64_t{1}, input, self.m_state};
    }
    const StringView m_deps[1] = {"EventCounter"};
    Span<const uint32_t> m_inputs;
    Span<Record> m_records;
    bool m_cancel;
    EventCounterPlugin* m_service = nullptr;
    size_t m_cursor = 0;
    uint32_t m_state = 0;
};

class ConfiguredSim final : public IPlugin {
public:
    ConfiguredSim(uint32_t seed, bool cancel) : m_state(seed), m_cancel(cancel) {}
    StringView Name() const override {
        return "ConfiguredSim";
    }
    Span<const StringView> Dependencies() const override {
        return {m_deps, 1};
    }
    Result<void> Build(PluginContext& ctx) override {
        m_service = ctx.Services().Find<EventCounterPlugin>();
        if (!m_service) {
            return Error{ErrorCode::MissingDependency, "Shell", "EventCounter"};
        }
        const Result<void> result = ctx.RegisterStageSystem(Stage::FixedUpdate, "ConfiguredStep", {Step, this});
        if (m_cancel) {
            ctx.CancelStartup();
        }
        return result;
    }
    uint32_t State() const noexcept {
        return m_state;
    }

private:
    static void Step(void* state, float) {
        ConfiguredSim& self = *static_cast<ConfiguredSim*>(state);
        if (self.m_service == nullptr) {
            return;
        }
        ++self.m_steps;
        self.m_state = self.m_state * 33u + self.m_steps + self.m_service->events;
    }
    const StringView m_deps[1] = {"EventCounter"};
    EventCounterPlugin* m_service = nullptr;
    uint32_t m_steps = 0;
    uint32_t m_state = 0;
    bool m_cancel = false;
};
} // namespace

Result<void> EventCounterPlugin::Build(PluginContext& ctx) {
    Result<void> registered = ctx.Services().Register(this, ctx.Scope());
    if (!registered) {
        return registered;
    }
    return ctx.SubscribeControlEvent(
        m_event, {[](void* target, Span<const uint8_t>) { ++static_cast<EventCounterPlugin*>(target)->events; }, this});
}

Result<void> Replay(Span<const uint32_t> inputs, Span<Record> records, bool cancel) {
    if ((inputs.Size() > 0u && inputs.Data() == nullptr) ||
        (records.Size() > 0u && records.Data() == nullptr)) {
        return Error{ErrorCode::InvalidArgument, "Shell", "null span"};
    }
    if (inputs.Size() > UINT32_MAX || inputs.Size() > records.Size()) {
        return Error{ErrorCode::BufferTooSmall, "Shell", "records"};
    }
    pal::HeadlessHost host;
    Result<void> result{};
    {
        StringInternTable names(host.heap.Context());
        StringName event;
        if (!names.TryIntern("Pulse", event)) {
            return Error{ErrorCode::OutOfMemory, "Shell", "event"};
        }
        Unique<EngineApp> instance =
            MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.headless = true, .workers = 2});
        if (!instance) {
            return Error{ErrorCode::OutOfMemory, "Shell", "app"};
        }
        EngineApp& app = *instance;
        result = app.Inject(host.Services());
        if (result) {
            result = app.AddPlugin(Own<Simulation>(inputs, records, cancel));
        }
        if (result) {
            result = app.AddPlugin(Own<EventCounterPlugin>(event));
        }
        if (result) {
            result = app.Initialize();
        }
        if (result) {
            app.Emit(event);
            for (size_t i = 0; i < inputs.Size() && result; ++i) {
                result = app.StepFixedTicks(1);
                if (result && (app.CurrentTick() != records[i].tick || app.CommittedTick() != records[i].tick)) {
                    result = Error{ErrorCode::InvalidState, "Shell", "tick"};
                }
            }
        }
        app.Shutdown();
        if (!app.Stopped() || app.Services() || app.Effects()) {
            return Error{ErrorCode::InternalError, "Shell", "residue"};
        }
    }
    if (host.heap.ActiveCount() != 0u || host.heap.ActiveBytes() != 0u) {
        return Error{ErrorCode::InternalError, "Shell", "leak"};
    }
    return result;
}

ExitCode MapErrorToExitCode(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return ExitCode::Ok;
        case ErrorCode::InvalidArgument:
        case ErrorCode::InvalidEncoding:
            return ExitCode::InvalidConfig;
        case ErrorCode::NotFound:
            return ExitCode::MissingManifest;
        case ErrorCode::Canceled:
            return ExitCode::Canceled;
        case ErrorCode::InternalError:
            return ExitCode::InternalError;
        default:
            return ExitCode::RuntimeFailure;
    }
}

const char* ExitCodeName(ExitCode code) noexcept {
    switch (code) {
        case ExitCode::Ok:
            return "ok";
        case ExitCode::InvalidArguments:
            return "invalid_arguments";
        case ExitCode::InvalidConfig:
            return "invalid_config";
        case ExitCode::MissingManifest:
            return "missing_manifest";
        case ExitCode::RuntimeFailure:
            return "runtime_failure";
        case ExitCode::Canceled:
            return "canceled";
        case ExitCode::InternalError:
            return "internal_error";
        default:
            return "unknown";
    }
}

Result<void> ValidateManifestPath(StringView path, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid allocator"};
    }
    if (path.IsEmpty() || path.Size() >= kMaxManifestPathBytes) {
        return Error{ErrorCode::InvalidArgument, "Shell", "manifest path length"};
    }
    Result<pal::Path> normalized = pal::Normalize(path, allocator);
    if (!normalized) {
        return normalized.GetError();
    }
    return {};
}

Result<void> ValidateConfig(const RunConfig& config, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid allocator"};
    }
    if (config.ticks == 0u || config.ticks > kMaxHeadlessTicks) {
        return Error{ErrorCode::InvalidArgument, "Shell", "ticks out of range"};
    }
    if (!isfinite(config.fixedDeltaSeconds) || !(config.fixedDeltaSeconds > 0.0) ||
        config.fixedDeltaSeconds > kMaxHeadlessFixedDt) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid fixedDeltaSeconds"};
    }
    if (!isfinite(config.maxFrameDelta) || !(config.maxFrameDelta > 0.0) ||
        config.maxFrameDelta > kMaxHeadlessFrameDt) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid maxFrameDelta"};
    }
    if (config.maxSubSteps == 0u || config.maxSubSteps > kMaxHeadlessSubSteps) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid maxSubSteps"};
    }
    if (config.workers > kMaxHeadlessWorkers) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid workers"};
    }
    if (config.hasManifestPath) {
        size_t len = 0u;
        if (!BoundedStrLen(config.manifestPath, sizeof(config.manifestPath), len)) {
            return Error{ErrorCode::InvalidArgument, "Shell", "unterminated manifest path"};
        }
        Result<void> pathOk = ValidateManifestPath(StringView(config.manifestPath, len), allocator);
        if (!pathOk) {
            return pathOk;
        }
    }
    return {};
}

Result<RunConfig> ParseCliArgs(int argc, const char* const* argv, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid allocator"};
    }
    if (argc < 0 || (argc > 0 && argv == nullptr)) {
        return Error{ErrorCode::InvalidArgument, "Shell", "invalid argv"};
    }
    RunConfig cfg{};
    bool seenTicks = false;
    bool seenFixedDt = false;
    bool seenMaxFrameDt = false;
    bool seenMaxSubSteps = false;
    bool seenWorkers = false;
    bool seenManifest = false;

    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            return Error{ErrorCode::InvalidArgument, "Shell", "null argument"};
        }
        const StringView arg(argv[i]);
        if (arg.IsEmpty()) {
            return Error{ErrorCode::InvalidArgument, "Shell", "empty argument"};
        }
        if (arg == "--cancel-startup") {
            cfg.cancelStartup = true;
            continue;
        }

        auto splitOption = [&](StringView name, StringView& outVal) noexcept -> int {
            // Returns 1 if matched with value, -1 if matched but missing value, 0 if not matched.
            if (arg == name) {
                if (i + 1 >= argc || argv[i + 1] == nullptr) {
                    return -1;
                }
                outVal = StringView(argv[++i]);
                return 1;
            }
            if (arg.Size() > name.Size() && arg.StartsWith(name) && arg[name.Size()] == '=') {
                outVal = arg.Substr(name.Size() + 1u, arg.Size() - name.Size() - 1u);
                return 1;
            }
            return 0;
        };

        StringView val{};
        if (const int m = splitOption("--ticks", val); m != 0) {
            if (m < 0 || seenTicks || !ParseStrictU32(val, 1u, kMaxHeadlessTicks, cfg.ticks)) {
                return Error{ErrorCode::InvalidArgument, "Shell", "invalid --ticks"};
            }
            seenTicks = true;
            continue;
        }
        if (const int m = splitOption("--fixed-dt", val); m != 0) {
            if (m < 0 || seenFixedDt || !ParseStrictPositiveDouble(val, kMaxHeadlessFixedDt, cfg.fixedDeltaSeconds)) {
                return Error{ErrorCode::InvalidArgument, "Shell", "invalid --fixed-dt"};
            }
            seenFixedDt = true;
            continue;
        }
        if (const int m = splitOption("--max-frame-dt", val); m != 0) {
            if (m < 0 || seenMaxFrameDt || !ParseStrictPositiveDouble(val, kMaxHeadlessFrameDt, cfg.maxFrameDelta)) {
                return Error{ErrorCode::InvalidArgument, "Shell", "invalid --max-frame-dt"};
            }
            seenMaxFrameDt = true;
            continue;
        }
        if (const int m = splitOption("--max-substeps", val); m != 0) {
            if (m < 0 || seenMaxSubSteps || !ParseStrictU32(val, 1u, kMaxHeadlessSubSteps, cfg.maxSubSteps)) {
                return Error{ErrorCode::InvalidArgument, "Shell", "invalid --max-substeps"};
            }
            seenMaxSubSteps = true;
            continue;
        }
        if (const int m = splitOption("--workers", val); m != 0) {
            if (m < 0 || seenWorkers || !ParseStrictU32(val, 0u, kMaxHeadlessWorkers, cfg.workers)) {
                return Error{ErrorCode::InvalidArgument, "Shell", "invalid --workers"};
            }
            seenWorkers = true;
            continue;
        }
        if (const int m = splitOption("--manifest", val); m != 0) {
            if (m < 0 || seenManifest || !ValidateManifestPath(val, allocator)) {
                return Error{ErrorCode::InvalidArgument, "Shell", "invalid --manifest"};
            }
            CopyBounded(cfg.manifestPath, sizeof(cfg.manifestPath), val.Data(), val.Size());
            cfg.hasManifestPath = true;
            seenManifest = true;
            continue;
        }
        return Error{ErrorCode::InvalidArgument, "Shell", "unknown argument"};
    }

    Result<void> valid = ValidateConfig(cfg, allocator);
    if (!valid) {
        return valid.GetError();
    }
    return cfg;
}

RunReport ExecuteConfiguredRun(const RunConfig& config, pal::HeadlessHost* externalHost) noexcept {
    RunReport report{};
    pal::HeadlessHost localHost;
    pal::HeadlessHost& host = externalHost != nullptr ? *externalHost : localHost;
    const uint64_t baselineAllocs = host.heap.ActiveCount();
    const uint64_t baselineBytes = host.heap.ActiveBytes();

    Result<void> cfgOk = ValidateConfig(config, host.heap.Context());
    if (!cfgOk) {
        report.exitCode = ExitCode::InvalidConfig;
        report.errorCode = cfgOk.Code();
        CopyBounded(report.diagnostic, sizeof(report.diagnostic), cfgOk.GetError().message.Data(),
                    cfgOk.GetError().message.Size());
        report.activeAllocations = host.heap.ActiveCount() - baselineAllocs;
        report.activeBytes = host.heap.ActiveBytes() - baselineBytes;
        return report;
    }

    uint32_t seed = 0u;
    if (config.hasManifestPath) {
        size_t pathLen = 0u;
        (void)BoundedStrLen(config.manifestPath, sizeof(config.manifestPath), pathLen);
        Result<Array<uint8_t>> manifestBytes = host.ReadFileSync(StringView(config.manifestPath, pathLen));
        if (!manifestBytes) {
            report.errorCode = manifestBytes.Code();
            report.exitCode = MapErrorToExitCode(report.errorCode);
            CopyBounded(report.diagnostic, sizeof(report.diagnostic), manifestBytes.GetError().message.Data(),
                        manifestBytes.GetError().message.Size());
            report.activeAllocations = host.heap.ActiveCount() - baselineAllocs;
            report.activeBytes = host.heap.ActiveBytes() - baselineBytes;
            return report;
        }
        if (manifestBytes.Value().IsEmpty()) {
            report.errorCode = ErrorCode::InvalidArgument;
            report.exitCode = ExitCode::InvalidConfig;
            CopyCstrBounded(report.diagnostic, sizeof(report.diagnostic), "empty manifest");
            report.activeAllocations = host.heap.ActiveCount() - baselineAllocs;
            report.activeBytes = host.heap.ActiveBytes() - baselineBytes;
            return report;
        }
        seed = static_cast<uint32_t>(Fnv1a64(manifestBytes.Value().Data(), manifestBytes.Value().Size()) & 0xFFFFFFFFu);
        report.manifestLoaded = true;
    }

    Result<void> runStatus{};
    {
        StringInternTable names(host.heap.Context());
        StringName event;
        if (!names.TryIntern("Pulse", event)) {
            report.errorCode = ErrorCode::OutOfMemory;
            report.exitCode = ExitCode::RuntimeFailure;
            CopyCstrBounded(report.diagnostic, sizeof(report.diagnostic), "intern failed");
            report.activeAllocations = host.heap.ActiveCount() - baselineAllocs;
            report.activeBytes = host.heap.ActiveBytes() - baselineBytes;
            return report;
        }

        EngineConfig engineCfg{};
        engineCfg.fixedDeltaSeconds = config.fixedDeltaSeconds;
        engineCfg.maxFrameDelta = config.maxFrameDelta;
        engineCfg.maxSubSteps = config.maxSubSteps;
        engineCfg.headless = true;
        engineCfg.workers = config.workers;

        Unique<EngineApp> instance = MakeUnique<EngineApp>(host.heap.Context(), engineCfg);
        if (!instance) {
            report.errorCode = ErrorCode::OutOfMemory;
            report.exitCode = ExitCode::RuntimeFailure;
            CopyCstrBounded(report.diagnostic, sizeof(report.diagnostic), "app alloc failed");
            report.activeAllocations = host.heap.ActiveCount() - baselineAllocs;
            report.activeBytes = host.heap.ActiveBytes() - baselineBytes;
            return report;
        }
        EngineApp& app = *instance;
        Unique<IPlugin> simOwned = Own<ConfiguredSim>(seed, config.cancelStartup);
        ConfiguredSim* sim = static_cast<ConfiguredSim*>(simOwned.Get());
        runStatus = app.Inject(host.Services());
        if (runStatus) {
            runStatus = app.AddPlugin(std::move(simOwned));
        }
        if (runStatus) {
            runStatus = app.AddPlugin(Own<EventCounterPlugin>(event));
        }
        if (runStatus) {
            runStatus = app.Initialize();
        }
        if (runStatus) {
            app.Emit(event);
            for (uint32_t t = 0u; t < config.ticks && runStatus; ++t) {
                runStatus = app.StepFixedTicks(1u);
            }
            report.executedTicks = app.CurrentTick();
            report.committedTicks = app.CommittedTick();
            if (sim != nullptr) {
                report.finalState = sim->State();
            }
        }
        app.Shutdown();
        if (!app.Stopped() || app.Services() != 0u || app.Effects() != 0u) {
            runStatus = Error{ErrorCode::InternalError, "Shell", "residue"};
        }
    }

    report.activeAllocations = host.heap.ActiveCount() >= baselineAllocs ? (host.heap.ActiveCount() - baselineAllocs) : 0u;
    report.activeBytes = host.heap.ActiveBytes() >= baselineBytes ? (host.heap.ActiveBytes() - baselineBytes) : 0u;
    if (runStatus && (report.activeAllocations != 0u || report.activeBytes != 0u)) {
        runStatus = Error{ErrorCode::InternalError, "Shell", "leak detected"};
    }
    report.errorCode = runStatus.Code();
    report.exitCode = MapErrorToExitCode(report.errorCode);
    if (runStatus) {
        CopyCstrBounded(report.diagnostic, sizeof(report.diagnostic), "ok");
    } else {
        CopyBounded(report.diagnostic, sizeof(report.diagnostic), runStatus.GetError().message.Data(),
                    runStatus.GetError().message.Size());
    }
    return report;
}

size_t FormatRunReport(const RunReport& report, char* out, size_t capacity) noexcept {
    ReportBuilder b{out, capacity, 0u};
    b.Append("HeadlessRun exit=");
    b.AppendI32(static_cast<int32_t>(report.exitCode));
    b.Append(" status=");
    b.Append(ExitCodeName(report.exitCode));
    b.Append(" ticks=");
    b.AppendU64(report.executedTicks);
    b.Append(" committed=");
    b.AppendU64(report.committedTicks);
    b.Append(" state=");
    b.AppendU32(report.finalState);
    b.Append(" manifest=");
    b.Append(report.manifestLoaded ? "1" : "0");
    b.Append(" leaks=");
    b.AppendU64(report.activeAllocations);
    b.Append(" leakBytes=");
    b.AppendU64(report.activeBytes);
    b.Append(" diag=");
    if (report.diagnostic[0] != '\0') {
        b.AppendSanitized(report.diagnostic, sizeof(report.diagnostic));
    } else {
        b.Append("none");
    }
    b.Finish();
    return b.total;
}
} // namespace nova::headless
