#pragma once
#include <kernel.hpp>
#include <stddef.h>
#include <stdint.h>

namespace nova::headless {
// Test service counting control events and shutdown hooks.
class EventCounterPlugin final : public IPlugin {
public:
    explicit EventCounterPlugin(StringName event) : m_event(event) {}
    StringView Name() const override {
        return "EventCounter";
    }
    Result<void> Build(PluginContext& ctx) override;
    void Shutdown(PluginContext&) override {
        ++shutdowns;
    }
    unsigned events = 0;
    unsigned shutdowns = 0;

private:
    StringName m_event;
};
template <class T, class... Args> Unique<IPlugin> Own(Args&&... args) {
    T* object = new (std::nothrow) T(std::forward<Args>(args)...);
    return {object, [](IPlugin* plugin, void*) noexcept { delete plugin; }, nullptr};
}
struct Record {
    uint64_t tick = 0;
    uint32_t input = 0;
    uint32_t state = 0;
    bool operator==(const Record&) const = default;
};
[[nodiscard]] Result<void> Replay(Span<const uint32_t> inputs, Span<Record> records, bool cancel = false);

// Deterministic headless shell CLI/config limits (zero-STL, ADR-0012).
inline constexpr uint32_t kMaxHeadlessTicks = 1000000u;
inline constexpr uint32_t kMaxHeadlessWorkers = 8u;
inline constexpr uint32_t kMaxHeadlessSubSteps = 256u;
inline constexpr size_t kMaxManifestPathBytes = 256u;
inline constexpr size_t kMaxReportDiagnosticBytes = 256u;

enum class ExitCode : int32_t {
    Ok = 0,
    InvalidArguments = 2,
    InvalidConfig = 3,
    MissingManifest = 4,
    RuntimeFailure = 5,
    Canceled = 6,
    InternalError = 7,
};

struct RunConfig {
    uint32_t ticks = 5u;
    double fixedDeltaSeconds = 1.0 / 60.0;
    double maxFrameDelta = 0.25;
    uint32_t maxSubSteps = 4u;
    uint32_t workers = 0u;
    bool cancelStartup = false;
    bool hasManifestPath = false;
    char manifestPath[kMaxManifestPathBytes]{};
};

struct RunReport {
    ExitCode exitCode = ExitCode::Ok;
    ErrorCode errorCode = ErrorCode::Ok;
    uint64_t executedTicks = 0;
    uint64_t committedTicks = 0;
    uint32_t finalState = 0;
    uint64_t activeAllocations = 0;
    uint64_t activeBytes = 0;
    bool manifestLoaded = false;
    char diagnostic[kMaxReportDiagnosticBytes]{};
};

[[nodiscard]] ExitCode MapErrorToExitCode(ErrorCode code) noexcept;
[[nodiscard]] const char* ExitCodeName(ExitCode code) noexcept;
[[nodiscard]] Result<void> ValidateManifestPath(StringView path, AllocatorContext allocator) noexcept;
[[nodiscard]] Result<void> ValidateConfig(const RunConfig& config, AllocatorContext allocator) noexcept;
[[nodiscard]] Result<RunConfig> ParseCliArgs(int argc, const char* const* argv,
                                             AllocatorContext allocator) noexcept;
[[nodiscard]] RunReport ExecuteConfiguredRun(const RunConfig& config,
                                             pal::HeadlessHost* externalHost = nullptr) noexcept;
// Formats a bounded, single-line run report into out[0..capacity-1].
// Always null-terminates when capacity > 0; returns the full required length (excluding NUL).
[[nodiscard]] size_t FormatRunReport(const RunReport& report, char* out, size_t capacity) noexcept;
} // namespace nova::headless
