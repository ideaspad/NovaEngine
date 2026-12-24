#include "kernel.hpp"
#include <math.h>
#include <stdlib.h>
namespace nova {
namespace {
constexpr double kTicksPerSecondF = 144000000000000.0; // 2^16 * 3^2 * 5^12 (exact for 30/60/120/144/240/64 Hz & ms/us/ns/ps)
constexpr double kMaxExactDeltaSeconds = 86400.0;      // 86400 * kTicksPerSecond = 1.24416e19 < UINT64_MAX

uint64_t SecondsToTicks(double seconds) {
    if (seconds <= 0.0) {
        return 0;
    }
    const double whole = floor(seconds);
    const double frac = seconds - whole;
    const uint64_t wholeTicks = static_cast<uint64_t>(whole) * kTicksPerSecond;
    const uint64_t fracTicks = static_cast<uint64_t>(floor(frac * kTicksPerSecondF + 0.5));
    return wholeTicks + fracTicks;
}

double TicksToSeconds(uint64_t ticks) {
    const uint64_t whole = ticks / kTicksPerSecond;
    const uint64_t frac = ticks % kTicksPerSecond;
    return static_cast<double>(whole) + static_cast<double>(frac) / kTicksPerSecondF;
}

bool ScaleTicksExact(uint64_t unscaledTicks, double scale, uint64_t& outScaledTicks) noexcept {
    if (unscaledTicks == 0 || scale == 0.0) {
        outScaledTicks = 0;
        return true;
    }
    if (scale == 1.0) {
        outScaledTicks = unscaledTicks;
        return true;
    }
    const uint64_t whole = unscaledTicks / kTicksPerSecond;
    const uint64_t frac = unscaledTicks % kTicksPerSecond;
    const double fracScaledF = static_cast<double>(frac) * scale;
    if (!isfinite(fracScaledF) || fracScaledF < 0.0) {
        return false;
    }
    const uint64_t fracScaled = static_cast<uint64_t>(floor(fracScaledF + 0.5));
    if (whole == 0) {
        outScaledTicks = fracScaled;
        return true;
    }
    const double wholeScaledSec = static_cast<double>(whole) * scale;
    if (!isfinite(wholeScaledSec) || wholeScaledSec < 0.0 || wholeScaledSec > kMaxExactDeltaSeconds) {
        return false;
    }
    const uint64_t wholeScaledTicks = SecondsToTicks(wholeScaledSec);
    if (fracScaled > UINT64_MAX - wholeScaledTicks) {
        return false;
    }
    outScaledTicks = wholeScaledTicks + fracScaled;
    return true;
}

uint64_t ElapsedMicros(double startSec, double endSec) noexcept {
    if (!isfinite(startSec) || !isfinite(endSec) || endSec <= startSec) {
        return 0;
    }
    const double deltaSec = endSec - startSec;
    if (!isfinite(deltaSec) || deltaSec <= 0.0) {
        return 0;
    }
    const double micros = deltaSec * 1000000.0;
    if (!isfinite(micros) || micros >= static_cast<double>(UINT64_MAX)) {
        return UINT64_MAX;
    }
    return static_cast<uint64_t>(floor(micros + 0.5));
}

uint64_t SelectTimingMetric(const FrameTimingSample& sample, FrameTimingMetric metric) noexcept {
    switch (metric) {
        case FrameTimingMetric::Sim:
            return sample.simUs;
        case FrameTimingMetric::Render:
            return sample.renderUs;
        case FrameTimingMetric::Total:
        default:
            return sample.totalUs;
    }
}

uint64_t NearestRankPercentile(const uint64_t* sorted, uint32_t count, uint32_t percent) noexcept {
    if (count == 0) {
        return 0;
    }
    const uint32_t rank = (percent * count + 99u) / 100u;
    const uint32_t idx = rank > 0u ? (rank - 1u) : 0u;
    return sorted[idx < count ? idx : (count - 1u)];
}

void ShellSortU64(uint64_t* values, uint32_t count) noexcept {
    static constexpr uint32_t kGaps[5] = {57u, 23u, 10u, 4u, 1u};
    for (uint32_t g = 0; g < 5u; ++g) {
        const uint32_t gap = kGaps[g];
        for (uint32_t i = gap; i < count; ++i) {
            const uint64_t key = values[i];
            uint32_t j = i;
            while (j >= gap && values[j - gap] > key) {
                values[j] = values[j - gap];
                j -= gap;
            }
            values[j] = key;
        }
    }
}

Error Fail(ErrorCode code, StringView message) {
    return {code, "Kernel", message};
}
void ClearStage(void* target) {
    *static_cast<StageSystemEntry*>(target) = {};
}
void ClearEvent(void* target) {
    *static_cast<ControlEntry*>(target) = {};
}
bool RunsAfter(const StageSystemEntry& a, const StageSystemEntry& b) {
    if (a.stage != b.stage) {
        return a.stage > b.stage;
    }
    return a.phase != b.phase ? a.phase > b.phase : a.order > b.order;
}
Result<void> ValidateBarriers(Span<StageSystemEntry> stages) {
    bool present[static_cast<unsigned>(FixedPhase::ApplyResults) + 1]{};
    for (size_t index = 0; index < stages.Size(); ++index) {
        const StageSystemEntry& entry = stages[index];
        if (entry.stage != Stage::FixedUpdate) {
            continue;
        }
        bool& seen = present[static_cast<unsigned>(entry.phase)];
        if (seen && entry.phase == FixedPhase::StructuralCommit) {
            return Fail(ErrorCode::AlreadyExists, "duplicate structural commit");
        }
        seen = true;
    }
    for (unsigned i = static_cast<unsigned>(FixedPhase::Hierarchy); i <= static_cast<unsigned>(FixedPhase::ApplyResults);
         ++i) {
        if (present[i] && !present[i - 1]) {
            return Fail(ErrorCode::MissingDependency, "missing fixed phase prerequisite");
        }
    }
    return {};
}
} // namespace

KernelTimeScaleController::KernelTimeScaleController() noexcept
    : m_timeScale(kDefaultTimeScale),
      m_hitstopRemainingTicks(0),
      m_maxHitstopTicks(SecondsToTicks(kDefaultMaxHitstopSeconds)),
      m_hitstopTriggerCount(0) {}

void KernelTimeScaleController::Reset() noexcept {
    m_timeScale = kDefaultTimeScale;
    m_hitstopRemainingTicks = 0;
    m_maxHitstopTicks = SecondsToTicks(kDefaultMaxHitstopSeconds);
    m_hitstopTriggerCount = 0;
}

void KernelTimeScaleController::ClearHitstop() noexcept {
    m_hitstopRemainingTicks = 0;
}

Result<void> KernelTimeScaleController::SetTimeScale(double scale) noexcept {
    if (!isfinite(scale) || scale < kMinTimeScale || scale > kMaxTimeScale) {
        return Fail(ErrorCode::InvalidArgument, "time scale");
    }
    m_timeScale = (scale == 0.0) ? 0.0 : scale;
    return {};
}

Result<void> KernelTimeScaleController::SetMaxHitstopSeconds(double maxSeconds) noexcept {
    if (!isfinite(maxSeconds) || maxSeconds <= 0.0 || maxSeconds > kAbsoluteMaxHitstopSeconds) {
        return Fail(ErrorCode::InvalidArgument, "max hitstop");
    }
    uint64_t capTicks = SecondsToTicks(maxSeconds);
    if (capTicks == 0) {
        capTicks = 1;
    }
    m_maxHitstopTicks = capTicks;
    if (m_hitstopRemainingTicks > m_maxHitstopTicks) {
        m_hitstopRemainingTicks = m_maxHitstopTicks;
    }
    return {};
}

Result<void> KernelTimeScaleController::TriggerHitstop(double unscaledDurationSec, HitstopPolicy policy) noexcept {
    if (!isfinite(unscaledDurationSec) || unscaledDurationSec < 0.0) {
        return Fail(ErrorCode::InvalidArgument, "hitstop duration");
    }
    if (policy != HitstopPolicy::ExtendMax && policy != HitstopPolicy::AccumulateClamped &&
        policy != HitstopPolicy::Replace) {
        return Fail(ErrorCode::InvalidArgument, "hitstop policy");
    }
    const double maxSec = TicksToSeconds(m_maxHitstopTicks);
    const double clampedSec = unscaledDurationSec > maxSec ? maxSec : unscaledDurationSec;
    uint64_t reqTicks = SecondsToTicks(clampedSec);
    if (unscaledDurationSec > 0.0 && reqTicks == 0) {
        reqTicks = 1;
    }
    if (reqTicks > m_maxHitstopTicks) {
        reqTicks = m_maxHitstopTicks;
    }
    switch (policy) {
        case HitstopPolicy::ExtendMax:
            if (reqTicks > m_hitstopRemainingTicks) {
                m_hitstopRemainingTicks = reqTicks;
            }
            break;
        case HitstopPolicy::AccumulateClamped: {
            const uint64_t headroom =
                m_maxHitstopTicks > m_hitstopRemainingTicks ? (m_maxHitstopTicks - m_hitstopRemainingTicks) : 0;
            const uint64_t add = reqTicks < headroom ? reqTicks : headroom;
            m_hitstopRemainingTicks += add;
            break;
        }
        case HitstopPolicy::Replace:
            m_hitstopRemainingTicks = reqTicks;
            break;
    }
    if (reqTicks > 0) {
        ++m_hitstopTriggerCount;
    }
    return {};
}

Result<TimeScaleStep> KernelTimeScaleController::PreviewTicks(uint64_t unscaledTicks) const noexcept {
    TimeScaleStep step{};
    step.unscaledTicks = unscaledTicks;
    step.unscaledDt = TicksToSeconds(unscaledTicks);
    if (m_hitstopRemainingTicks > 0) {
        step.wasHitstop = true;
        step.hitstopJustEnded = (unscaledTicks >= m_hitstopRemainingTicks);
        step.scaledTicks = 0;
        step.scaledDt = 0.0;
        step.effectiveTimeScale = 0.0;
        return step;
    }
    uint64_t scaledTicks = 0;
    if (!ScaleTicksExact(unscaledTicks, m_timeScale, scaledTicks)) {
        return Fail(ErrorCode::Overflow, "time scale");
    }
    step.wasHitstop = false;
    step.hitstopJustEnded = false;
    step.scaledTicks = scaledTicks;
    step.scaledDt = TicksToSeconds(scaledTicks);
    step.effectiveTimeScale = m_timeScale;
    return step;
}

Result<TimeScaleStep> KernelTimeScaleController::Advance(double unscaledDeltaSeconds) noexcept {
    if (!isfinite(unscaledDeltaSeconds) || unscaledDeltaSeconds < 0.0) {
        return Fail(ErrorCode::InvalidArgument, "delta");
    }
    if (unscaledDeltaSeconds > kMaxExactDeltaSeconds) {
        return Fail(ErrorCode::Overflow, "delta");
    }
    return AdvanceTicks(SecondsToTicks(unscaledDeltaSeconds));
}

Result<TimeScaleStep> KernelTimeScaleController::AdvanceTicks(uint64_t unscaledTicks) noexcept {
    Result<TimeScaleStep> preview = PreviewTicks(unscaledTicks);
    if (!preview) {
        return preview;
    }
    if (m_hitstopRemainingTicks > 0) {
        if (unscaledTicks >= m_hitstopRemainingTicks) {
            m_hitstopRemainingTicks = 0;
        } else {
            m_hitstopRemainingTicks -= unscaledTicks;
        }
    }
    return preview;
}

double KernelTimeScaleController::MaxHitstopSeconds() const noexcept {
    return TicksToSeconds(m_maxHitstopTicks);
}

double KernelTimeScaleController::HitstopRemainingSeconds() const noexcept {
    return TicksToSeconds(m_hitstopRemainingTicks);
}

void FrameTimingRing::Reset() noexcept {
    m_samples.Fill({});
    m_writeIndex = 0;
    m_count = 0;
    m_totalRecorded = 0;
}

void FrameTimingRing::Record(const FrameTimingSample& sample) noexcept {
    m_samples[m_writeIndex] = sample;
    m_writeIndex = (m_writeIndex + 1u) % static_cast<uint32_t>(kCapacity);
    if (m_count < static_cast<uint32_t>(kCapacity)) {
        ++m_count;
    }
    ++m_totalRecorded;
}

void FrameTimingRing::Record(uint64_t simUs, uint64_t renderUs, uint64_t totalUs, uint32_t fixedStepsExecuted,
                             bool wasHitstop) noexcept {
    Record(FrameTimingSample{simUs, renderUs, totalUs, fixedStepsExecuted, wasHitstop});
}

FrameTimingSummary FrameTimingRing::ComputeSummary(FrameTimingMetric metric) const noexcept {
    FrameTimingSummary summary{};
    if (m_count == 0) {
        return summary;
    }
    uint64_t sorted[kCapacity]{};
    for (uint32_t i = 0; i < m_count; ++i) {
        sorted[i] = SelectTimingMetric(m_samples[i], metric);
    }
    ShellSortU64(sorted, m_count);
    double sum = 0.0;
    for (uint32_t i = 0; i < m_count; ++i) {
        sum += static_cast<double>(sorted[i]);
    }
    summary.p50Us = NearestRankPercentile(sorted, m_count, 50u);
    summary.p95Us = NearestRankPercentile(sorted, m_count, 95u);
    summary.p99Us = NearestRankPercentile(sorted, m_count, 99u);
    summary.maxUs = sorted[m_count - 1u];
    summary.meanUs = sum / static_cast<double>(m_count);
    summary.sampleCount = m_count;
    return summary;
}

uint32_t FrameTimingRing::HitstopFrameCount() const noexcept {
    uint32_t count = 0;
    for (uint32_t i = 0; i < m_count; ++i) {
        if (m_samples[i].wasHitstop) {
            ++count;
        }
    }
    return count;
}

const FrameTimingSample* FrameTimingRing::SampleAt(size_t chronologicalIndex) const noexcept {
    if (chronologicalIndex >= static_cast<size_t>(m_count)) {
        return nullptr;
    }
    const size_t oldest = (m_count < static_cast<uint32_t>(kCapacity)) ? 0u : static_cast<size_t>(m_writeIndex);
    const size_t physical = (oldest + chronologicalIndex) % kCapacity;
    return &m_samples[physical];
}

const FrameTimingSample* FrameTimingRing::Latest() const noexcept {
    if (m_count == 0) {
        return nullptr;
    }
    return SampleAt(static_cast<size_t>(m_count - 1u));
}

Result<void> EffectScope::Track(CleanupFn fn) {
    if (!fn) {
        return Fail(ErrorCode::InvalidArgument, "cleanup");
    }
    if (!HasSpace()) {
        return Fail(ErrorCode::OutOfCapacity, "effects");
    }
    m_entries[m_count++].callback = std::move(fn);
    return {};
}
void EffectScope::DisposeAll() {
    if (m_disposing) {
        return;
    }
    m_disposing = true;
    while (m_count) {
        Entry& entry = m_entries[--m_count];
        if (entry.services) {
            entry.services->Remove(entry.key, entry.generation);
        } else {
            entry.callback.Invoke();
        }
        entry = {};
    }
    m_disposing = false;
}
bool ServiceRegistry::SetAllocator(AllocatorContext allocator) noexcept {
    if (m_locked || Count() != 0) {
        return false;
    }
    m_services.Release();
    m_inlineEntries.Fill({});
    m_inlineCount = 0;
    m_services = FlatHashMap<uint64_t, Binding>(allocator);
    return true;
}
void ServiceRegistry::Release() noexcept {
    if (m_locked || Count() != 0) {
        return;
    }
    m_services.Release();
    m_inlineEntries.Fill({});
    m_inlineCount = 0;
}
void* ServiceRegistry::FindRaw(uint64_t key) const noexcept {
    if (HasInjectedAllocator()) {
        const Binding* entry = m_services.Find(key);
        return entry ? entry->service : nullptr;
    }
    for (size_t i = 0; i < m_inlineEntries.Size(); ++i) {
        if (m_inlineEntries[i].occupied && m_inlineEntries[i].key == key) {
            return m_inlineEntries[i].binding.service;
        }
    }
    return nullptr;
}
bool ServiceRegistry::EraseRaw(uint64_t key) noexcept {
    if (HasInjectedAllocator()) {
        return m_services.TryRemove(key);
    }
    for (size_t i = 0; i < m_inlineEntries.Size(); ++i) {
        if (m_inlineEntries[i].occupied && m_inlineEntries[i].key == key) {
            m_inlineEntries[i] = {};
            --m_inlineCount;
            return true;
        }
    }
    return false;
}
Result<void> ServiceRegistry::RegisterRaw(uint64_t key, void* service, EffectScope& owner) {
    if (m_locked) {
        return Fail(ErrorCode::InvalidState, "runtime");
    }
    if (!service) {
        return Fail(ErrorCode::InvalidArgument, "service");
    }
    if (FindRaw(key) != nullptr) {
        return Fail(ErrorCode::AlreadyExists, "service");
    }
    if (!owner.HasSpace() || m_next == UINT64_MAX) {
        return Fail(ErrorCode::OutOfCapacity, "cleanup");
    }
    if (HasInjectedAllocator()) {
        if (!m_services.Reserve(m_services.Size() + 1)) {
            return Fail(ErrorCode::OutOfMemory, "registry");
        }
        // No allocation or callouts between reserving the cleanup record and publishing it.
        EffectScope::Entry& entry = owner.m_entries[owner.m_count];
        entry = {EffectScope::CleanupFn{}, this, key, m_next + 1};
        if (m_services.TryInsert(key, Binding{service, entry.generation}) != decltype(m_services)::MapStatus::Ok) {
            entry = {};
            return Fail(ErrorCode::OutOfCapacity, "binding");
        }
        ++owner.m_count;
        ++m_next;
        return {};
    }
    size_t freeIdx = m_inlineEntries.Size();
    for (size_t i = 0; i < m_inlineEntries.Size(); ++i) {
        if (!m_inlineEntries[i].occupied) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == m_inlineEntries.Size()) {
        return Fail(ErrorCode::OutOfCapacity, "registry");
    }
    EffectScope::Entry& entry = owner.m_entries[owner.m_count];
    entry = {EffectScope::CleanupFn{}, this, key, m_next + 1};
    m_inlineEntries[freeIdx] = {key, Binding{service, entry.generation}, true};
    ++m_inlineCount;
    ++owner.m_count;
    ++m_next;
    return {};
}
void ServiceRegistry::Remove(uint64_t key, uint64_t generation) {
    if (HasInjectedAllocator()) {
        const Binding* found = m_services.Find(key);
        if (found && found->generation == generation) {
            (void)m_services.TryRemove(key);
        }
        return;
    }
    for (size_t i = 0; i < m_inlineEntries.Size(); ++i) {
        if (m_inlineEntries[i].occupied && m_inlineEntries[i].key == key &&
            m_inlineEntries[i].binding.generation == generation) {
            m_inlineEntries[i] = {};
            --m_inlineCount;
            return;
        }
    }
}
Result<void> ModuleGraph::Add(IPlugin& plugin) {
    const StringView name = plugin.Name();
    if (name.IsEmpty() || name.ContainsEmbeddedNul() || !name.CheckUtf8().IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "module");
    }
    const uint64_t id = StableId(name);
    for (unsigned i = 0; i < m_count; ++i) {
        if (m_systems[i].name == name || m_systems[i].stableId == id) {
            return Fail(ErrorCode::AlreadyExists, "module id");
        }
    }
    if (m_count == m_systems.Size()) {
        return Fail(ErrorCode::OutOfCapacity, "modules");
    }
    m_systems[m_count++] = {name, id, Stage::First, 0, {}, plugin.Dependencies()};
    return {};
}
Result<jobs::Plan> ModuleGraph::Sort(jobs::Chain& diagnostic) const {
    return jobs::Compile(m_systems.AsSpan().First(m_count), diagnostic, true);
}
ServiceRegistry& PluginContext::Services() {
    return m_app.m_services;
}
void PluginContext::CancelStartup() {
    m_app.Shutdown();
}
Result<void> PluginContext::RegisterStageSystem(Stage stage, StringView name, Callback<void(float)> cb, int32_t order) {
    return Register(stage, FixedPhase::Decision, name, std::move(cb), order);
}
Result<void> PluginContext::RegisterFixedSystem(FixedPhase phase, StringView name, Callback<void(float)> cb,
                                               int32_t order) {
    return Register(Stage::FixedUpdate, phase, name, std::move(cb), order);
}
Result<void> PluginContext::RegisterFixedStepCommit(Callback<void(uint64_t)> onCommit,
                                                    Callback<void(uint64_t, Stage, Error)> onRollback,
                                                    Callback<Result<void>(uint64_t)> onSeal) {
    if (m_app.m_state.load(std::memory_order_acquire) != EngineApp::State::Building || m_app.m_cancel) {
        return Fail(ErrorCode::InvalidState, "fixed step commit");
    }
    if (!onCommit) {
        return Fail(ErrorCode::InvalidArgument, "fixed step commit");
    }
    if (m_app.m_stepCommit.onCommit) {
        return Fail(ErrorCode::AlreadyExists, "fixed step commit");
    }
    if (!m_scope.HasSpace()) {
        return Fail(ErrorCode::OutOfCapacity, "effects");
    }
    Result<void> status = m_scope.Track(
        {[](void* target) { *static_cast<EngineApp::FixedStepCommitEntry*>(target) = {}; }, &m_app.m_stepCommit});
    if (!status) {
        return status;
    }
    m_app.m_stepCommit = {std::move(onCommit), std::move(onRollback), std::move(onSeal)};
    return {};
}
Result<void> PluginContext::Register(Stage stage, FixedPhase phase, StringView name, Callback<void(float)> cb,
                                    int32_t order) {
    if (m_app.m_state.load(std::memory_order_acquire) != EngineApp::State::Building || m_app.m_cancel ||
        !m_app.m_runtime) {
        return Fail(ErrorCode::InvalidState, "stage registration");
    }
    if (!cb || name.IsEmpty() || name.ContainsEmbeddedNul() || !name.CheckUtf8().IsValid() ||
        static_cast<unsigned>(stage) > 6 || phase > FixedPhase::ApplyResults) {
        return Fail(ErrorCode::InvalidArgument, "stage");
    }
    if (m_app.m_registered == m_app.m_runtime->stages.Size()) {
        return Fail(ErrorCode::OutOfCapacity, "stage");
    }
    if (!m_scope.HasSpace()) {
        return Fail(ErrorCode::OutOfCapacity, "effects");
    }
    String copy(MakeAllocatorContext(*m_app.m_host.memory));
    if (!copy.TryAssign(name)) {
        return Fail(ErrorCode::OutOfMemory, "stage name");
    }
    StageSystemEntry& slot = m_app.m_runtime->stages[m_app.m_registered];
    Result<void> status = m_scope.Track({ClearStage, &slot});
    if (!status) {
        return status;
    }
    slot = {std::move(copy), stage, order, std::move(cb), ++m_app.m_registered, phase};
    return {};
}
Result<void> PluginContext::SubscribeControlEvent(StringName eventId, Callback<void(Span<const uint8_t>)> cb) {
    if (m_app.m_state.load(std::memory_order_acquire) != EngineApp::State::Building || m_app.m_cancel ||
        !m_app.m_runtime) {
        return Fail(ErrorCode::InvalidState, "event registration");
    }
    if (!eventId.IsValid() || !cb) {
        return Fail(ErrorCode::InvalidArgument, "event");
    }
    if (m_app.m_subscribed == m_app.m_runtime->events.Size()) {
        return Fail(ErrorCode::OutOfCapacity, "events");
    }
    ControlEntry& slot = m_app.m_runtime->events[m_app.m_subscribed];
    Result<void> status = m_scope.Track({ClearEvent, &slot});
    if (!status) {
        return status;
    }
    slot = {eventId, std::move(cb)};
    ++m_app.m_subscribed;
    return {};
}
EngineApp::~EngineApp() {
    Shutdown();
    // Destruction with a live borrower violates the host lifetime contract. Never unload beneath it.
    if (!Stopped()) {
        abort();
    }
}
Result<void> EngineApp::Inject(pal::PlatformHostServices host) {
    if (!Stopped()) {
        return Fail(ErrorCode::InvalidState, "host");
    }
    m_host = host;
    if (m_host.memory != nullptr) {
        (void)m_services.SetAllocator(MakeAllocatorContext(*m_host.memory));
    } else {
        (void)m_services.SetAllocator({});
    }
    return m_host.Validate();
}
Result<void> EngineApp::AddPlugin(Unique<IPlugin> plugin) {
    if (!Stopped()) {
        return Fail(ErrorCode::InvalidState, "plugin");
    }
    if (!plugin) {
        return Fail(ErrorCode::InvalidArgument, "null plugin");
    }
    Result<void> result = m_graph.Add(*plugin);
    if (result) {
        m_plugins[m_graph.Count() - 1] = std::move(plugin);
    }
    return result;
}
Result<void> EngineApp::Initialize() {
    if (!Stopped()) {
        return Fail(ErrorCode::InvalidState, "already initialized");
    }
    Result<void> host = m_host.Validate();
    if (!host) {
        return host;
    }
    if (!isfinite(m_config.fixedDeltaSeconds) || m_config.fixedDeltaSeconds <= 0 || m_config.fixedDeltaSeconds > 1 ||
        !isfinite(m_config.maxFrameDelta) || m_config.maxFrameDelta <= 0 || m_config.maxFrameDelta > 3600 ||
        !m_config.maxSubSteps || Token() == UINT64_MAX) {
        return Fail(ErrorCode::InvalidArgument, "configuration");
    }
    Result<jobs::Plan> plan = m_graph.Sort(m_chain);
    if (!plan) {
        return plan.GetError();
    }
    if (!m_services.SetAllocator(MakeAllocatorContext(*m_host.memory))) {
        return Fail(ErrorCode::InvalidState, "registry");
    }
    Unique<RuntimeTables> runtime = MakeUnique<RuntimeTables>(MakeAllocatorContext(*m_host.memory));
    if (!runtime) {
        return Fail(ErrorCode::OutOfMemory, "runtime tables");
    }
    m_runtime = std::move(runtime);
    m_plan = plan.Value();
    m_cancel = false;
    m_deferredShutdown = false;
    m_state.store(State::Building, std::memory_order_release);
    m_tick = 0;
    m_committedTick = 0;
    m_accumulatorTicks = 0;
    m_stepTicks = SecondsToTicks(m_config.fixedDeltaSeconds);
    if (m_stepTicks == 0) {
        m_stepTicks = 1;
    }
    m_maxFrameTicks = SecondsToTicks(m_config.maxFrameDelta);
    if (m_maxFrameTicks == 0) {
        m_maxFrameTicks = 1;
    }
    m_droppedWholeSeconds = 0;
    m_droppedSubSecondTicks = 0;
    m_droppedOverflowSeconds = 0.0;
    m_timeScale.Reset();
    m_runtime->frameTiming.Reset();
    m_frameTime = {m_config.fixedDeltaSeconds, 0.0f, 0.0f, 0.0f, m_timeScale.TimeScale(), false};
    m_lastFrame = {};
    m_stepCommit = {};
    m_wasPaused = m_host.lifecycle->Paused();
    m_lifecycleRevision = m_host.lifecycle->Revision();
    for (; m_built < m_plan.count; ++m_built) {
        const unsigned i = m_plan.order[m_built];
        PluginContext ctx(*this, m_runtime->scopes[i]);
        Result<void> status = m_plugins[i]->Build(ctx);
        if (!status || m_cancel) {
            m_state.store(State::Disposing, std::memory_order_release);
            m_runtime->scopes[i].DisposeAll();
            Unwind();
            return status ? Result<void>(Fail(ErrorCode::Canceled, "startup")) : status;
        }
    }
    Result<void> barriers = ValidateBarriers(m_runtime->stages.AsSpan().Subspan(0, m_registered));
    if (!barriers) {
        Unwind();
        return barriers;
    }
    Result<void> pool = m_jobs.Start(MakeAllocatorContext(*m_host.memory), m_config.workers);
    if (!pool) {
        Unwind();
        return pool;
    }
    for (unsigned i = 0; i < m_registered; ++i) {
        StageSystemEntry* entry = &m_runtime->stages[i];
        unsigned j = i;
        while (j && RunsAfter(*m_runtime->schedule[j - 1], *entry)) {
            m_runtime->schedule[j] = m_runtime->schedule[j - 1];
            --j;
        }
        m_runtime->schedule[j] = entry;
    }
    for (unsigned first = 0; first < m_registered;) {
        const Stage stage = m_runtime->schedule[first]->stage;
        unsigned end = first + 1;
        while (end < m_registered && m_runtime->schedule[end]->stage == stage) {
            ++end;
        }
        m_stageRanges[static_cast<unsigned>(stage)] = m_runtime->schedule.AsSpan().Subspan(first, end - first);
        first = end;
    }
    m_services.LockForRuntime();
    m_state.store(State::Live, std::memory_order_release);
    m_epoch.fetch_add(1, std::memory_order_release);
    m_gate.store(0, std::memory_order_release);
    return {};
}
void EngineApp::Unwind() {
    m_state.store(State::Disposing, std::memory_order_release);
    m_services.UnlockForShutdown();
    if (m_runtime) {
        while (m_built) {
            const unsigned i = m_plan.order[--m_built];
            PluginContext ctx(*this, m_runtime->scopes[i]);
            m_plugins[i]->Shutdown(ctx);
            m_runtime->scopes[i].DisposeAll();
        }
    } else {
        m_built = 0;
    }
    m_services.Release();
    m_subscribed = 0;
    m_registered = 0;
    m_stepCommit = {};
    m_stageRanges.Fill({});
    m_runtime.Reset();
    m_frameTime = {};
    // CurrentTick and the frame report remain available for post-shutdown
    // diagnostics. Keep the same committed prefix until Initialize resets both.
    m_deferredShutdown = false;
    m_state.store(State::Idle, std::memory_order_release);
}
void EngineApp::Shutdown() {
    const State state = m_state.load(std::memory_order_acquire);
    if (state == State::Building) {
        m_cancel = true;
        return;
    }
    if (m_inCommitBoundary) {
        m_deferredShutdown = true;
        return;
    }
    if (state == State::Live) {
        if (m_frame) {
            AbortFrame(Fail(ErrorCode::Canceled, "shutdown"));
        }
        m_state.store(State::Draining, std::memory_order_release);
        m_gate.fetch_or(kClosed, std::memory_order_acq_rel);
        m_jobs.Close();
    }
    if (m_state.load(std::memory_order_acquire) != State::Draining ||
        m_gate.load(std::memory_order_acquire) != kClosed) {
        return;
    }
    if (m_jobs.Stop()) {
        Unwind();
    }
}
bool EngineApp::TryEnter(uint64_t token) {
    uint32_t count = m_gate.load(std::memory_order_acquire);
    while (count < kClosed - 1) {
        if (m_gate.compare_exchange_weak(count, count + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            if (Token() == token && Published()) {
                return true;
            }
            Leave();
            break;
        }
    }
    return false;
}
void EngineApp::Leave() {
    m_gate.fetch_sub(1, std::memory_order_release);
}
size_t EngineApp::Effects() const {
    if (!m_runtime) {
        return 0;
    }
    size_t count = 0;
    for (unsigned i = 0; i < m_graph.Count(); ++i) {
        count += m_runtime->scopes[i].TrackedCount();
    }
    return count;
}
void EngineApp::Emit(StringName id, Span<const uint8_t> payload) {
    if (!TryEnter(Token())) {
        return;
    }
    if (m_runtime) {
        for (unsigned i = 0; i < m_subscribed && Published() && m_frameError.IsOk(); ++i) {
            if (m_runtime->events[i].eventId == id) {
                m_runtime->events[i].callback.Invoke(payload);
            }
        }
    }
    Leave();
}
double EngineApp::PendingBacklogSeconds() const {
    return TicksToSeconds(m_accumulatorTicks);
}
double EngineApp::DroppedBacklogSeconds() const {
    return static_cast<double>(m_droppedWholeSeconds) +
           static_cast<double>(m_droppedSubSecondTicks) / kTicksPerSecondF + m_droppedOverflowSeconds;
}
float EngineApp::ComputeInterpolationAlpha() const noexcept {
    if (m_stepTicks == 0 || m_accumulatorTicks == 0) {
        return 0.0f;
    }
    if (m_accumulatorTicks >= m_stepTicks) {
        return 1.0f;
    }
    const double ratio = static_cast<double>(m_accumulatorTicks) / static_cast<double>(m_stepTicks);
    const float alpha = static_cast<float>(ratio);
    if (!(alpha > 0.0f)) {
        return 0.0f;
    }
    if (alpha >= 1.0f) {
        return 1.0f;
    }
    return alpha;
}
void EngineApp::AddDroppedTicks(uint64_t ticks) {
    const uint64_t addWhole = ticks / kTicksPerSecond;
    const uint64_t addSub = ticks % kTicksPerSecond;
    m_droppedSubSecondTicks += addSub;
    uint64_t carry = 0;
    if (m_droppedSubSecondTicks >= kTicksPerSecond) {
        m_droppedSubSecondTicks -= kTicksPerSecond;
        carry = 1;
    }
    const uint64_t totalWholeAdd = addWhole + carry;
    if (totalWholeAdd > UINT64_MAX - m_droppedWholeSeconds) {
        m_droppedOverflowSeconds += static_cast<double>(m_droppedWholeSeconds) + static_cast<double>(totalWholeAdd);
        m_droppedWholeSeconds = 0;
    } else {
        m_droppedWholeSeconds += totalWholeAdd;
    }
}
void EngineApp::AbortFrame(Error error) {
    if (!m_frame || m_inCommitBoundary || !m_frameError.IsOk()) {
        return;
    }
    if (error.IsOk()) {
        error = Fail(ErrorCode::InternalError, "frame aborted");
    }
    m_failedStage = m_currentStage;
    m_frameError = error;
}
void EngineApp::Invoke(Stage stage, float dt) {
    const Span<StageSystemEntry*> entries = m_stageRanges[static_cast<unsigned>(stage)];
    for (size_t i = 0; i < entries.Size() && Published() && m_frameError.IsOk(); ++i) {
        entries[i]->callback.Invoke(dt);
        if (!m_frameError.IsOk() || !Published()) {
            m_failedSystem = entries[i];
            break;
        }
    }
}
Result<void> EngineApp::Tick(double dt) {
    if (!isfinite(dt)) {
        return Fail(ErrorCode::InvalidArgument, "delta");
    }
    return Frame(0, dt < 0 ? 0 : dt);
}
Result<void> EngineApp::StepFixedTicks(uint32_t count) {
    return Frame(count, -1);
}
Result<void> EngineApp::Frame(uint32_t count, double dt) {
    if (m_frame || !TryEnter(Token())) {
        return Fail(ErrorCode::InvalidState, "frame");
    }
    m_frame = true;
    m_frameError = {};
    m_currentStage = Stage::First;
    m_failedStage = Stage::First;
    m_failedSystem = nullptr;
    m_inCommitBoundary = false;

    const double frameStartSec = m_host.clock ? m_host.clock->NowMonotonicSeconds() : 0.0;

    m_host.lifecycle->PumpControl();
    if (Published() && m_frameError.IsOk()) {
        m_host.io->Pump();
    }

    const double step = m_config.fixedDeltaSeconds;
    const bool realtime = dt >= 0;
    const double clampedUiDt = realtime ? (dt > m_config.maxFrameDelta ? m_config.maxFrameDelta : dt) : 0.0;
    FrameReport report{};
    report.startTick = m_tick;
    report.endTick = m_tick;
    report.beginAccumulatorTicks = m_accumulatorTicks;
    report.endAccumulatorTicks = m_accumulatorTicks;
    report.realtime = realtime;
    report.appliedTimeScale = m_timeScale.TimeScale();

    if (!Published() || !m_frameError.IsOk()) {
        const Error shutErr = m_frameError.IsOk() ? Fail(ErrorCode::Canceled, "shutdown") : m_frameError;
        report.hasError = true;
        report.failedStage = Stage::First;
        report.failedAttemptTick = m_tick;
        report.firstError = shutErr;
        m_frameTime = {step, 0.0f, 0.0f, ComputeInterpolationAlpha(), m_timeScale.TimeScale(),
                       m_timeScale.IsHitstopActive()};
        m_lastFrame = report;
        m_frameError = {};
        m_frame = false;
        Leave();
        return shutErr;
    }

    const bool paused = m_host.lifecycle->Paused();
    const uint64_t revision = m_host.lifecycle->Revision();
    bool suppressed = false;
    if (paused) {
        suppressed = true;
        count = 0;
        dt = 0;
        m_accumulatorTicks = 0;
        m_wasPaused = true;
        m_lifecycleRevision = revision;
    } else if (realtime && (m_wasPaused || m_lifecycleRevision != revision)) {
        // Scene §4.2 IsPausedOrJustResumed: reset baseline on the first realtime frame after resume/revision change.
        suppressed = true;
        count = 0;
        dt = 0;
        m_accumulatorTicks = 0;
        m_wasPaused = false;
        m_lifecycleRevision = revision;
    }
    report.suppressed = suppressed;

    const uint64_t stepTicks = m_stepTicks;
    uint64_t clampDropTicks = 0;
    double clampOverflowSec = 0.0;
    uint64_t inputTicks = 0;
    uint64_t clampedTicks = 0;
    uint64_t addedTicks = 0;
    bool accOverflow = false;
    bool wasHitstop = false;
    double visualDeltaSec = dt < 0 ? 0.0 : dt;
    if (realtime && !suppressed) {
        if (dt > m_config.maxFrameDelta) {
            const uint64_t maxTicks = m_maxFrameTicks;
            if (dt <= kMaxExactDeltaSeconds) {
                inputTicks = SecondsToTicks(dt);
                clampDropTicks = inputTicks > maxTicks ? (inputTicks - maxTicks) : 0;
                clampedTicks = inputTicks - clampDropTicks;
            } else {
                clampOverflowSec = dt - m_config.maxFrameDelta;
                clampedTicks = maxTicks;
                inputTicks = maxTicks;
            }
            dt = m_config.maxFrameDelta;
        } else {
            inputTicks = SecondsToTicks(dt);
            clampedTicks = inputTicks;
        }
        const Result<TimeScaleStep> scalePreview = m_timeScale.PreviewTicks(clampedTicks);
        if (!scalePreview) {
            accOverflow = true;
        } else {
            const TimeScaleStep scaleStep = scalePreview.Value();
            wasHitstop = scaleStep.wasHitstop;
            report.wasHitstop = wasHitstop;
            report.appliedTimeScale = scaleStep.effectiveTimeScale;
            visualDeltaSec = scaleStep.scaledDt;
            if (wasHitstop || scaleStep.effectiveTimeScale == 0.0) {
                addedTicks = 0;
                count = 0;
            } else {
                addedTicks = scaleStep.scaledTicks;
                if (addedTicks > UINT64_MAX - m_accumulatorTicks) {
                    accOverflow = true;
                } else {
                    const uint64_t candidateAcc = m_accumulatorTicks + addedTicks;
                    const uint64_t available = candidateAcc / stepTicks;
                    count = available < m_config.maxSubSteps ? static_cast<uint32_t>(available) : m_config.maxSubSteps;
                }
            }
        }
    }
    const bool tickOverflow = !accOverflow && (count > UINT64_MAX - m_tick);
    if (accOverflow || tickOverflow) {
        const Error ovErr = Fail(ErrorCode::Overflow, accOverflow ? "accumulator" : "tick");
        report.endTick = m_tick;
        report.endAccumulatorTicks = m_accumulatorTicks;
        report.hasError = true;
        report.failedStage = Stage::First;
        report.failedAttemptTick = m_tick;
        report.firstError = ovErr;
        m_frameTime = {step, 0.0f, static_cast<float>(clampedUiDt), ComputeInterpolationAlpha(),
                       m_timeScale.TimeScale(), m_timeScale.IsHitstopActive()};
        m_lastFrame = report;
        m_frameError = {};
        m_frame = false;
        Leave();
        return ovErr;
    }
    if (realtime && !suppressed) {
        (void)m_timeScale.AdvanceTicks(clampedTicks);
        if (clampDropTicks > 0) {
            AddDroppedTicks(clampDropTicks);
        }
        if (clampOverflowSec > 0.0) {
            m_droppedOverflowSeconds += clampOverflowSec;
        }
        m_accumulatorTicks += addedTicks;
    }
    report.requestedSteps = count;
    report.inputTicks = inputTicks;
    report.clampDroppedTicks = clampDropTicks;
    report.droppedOverflowSeconds = clampOverflowSec;

    const float frameDelta = visualDeltaSec <= 0.0 ? 0.0f : static_cast<float>(visualDeltaSec);
    m_frameTime.fixedDt = step;
    m_frameTime.visualDt = frameDelta;
    m_frameTime.uiUnscaledDt = static_cast<float>(clampedUiDt);
    m_frameTime.interpolationAlpha = ComputeInterpolationAlpha();
    m_frameTime.timeScale = m_timeScale.TimeScale();
    m_frameTime.hitstopActive = wasHitstop;

    const double simStartSec = m_host.clock ? m_host.clock->NowMonotonicSeconds() : 0.0;
    for (uint32_t i = 0; i < count && Published() && m_frameError.IsOk(); ++i) {
        const uint64_t prevTick = m_tick;
        const uint64_t attemptTick = prevTick + 1;
        const KernelTimeScaleController prevTimeScale = m_timeScale;
        m_tick = attemptTick;
        m_currentStage = Stage::First;
        Invoke(Stage::First, static_cast<float>(step));
        if (m_frameError.IsOk() && Published()) {
            m_currentStage = Stage::FixedUpdate;
            Invoke(Stage::FixedUpdate, static_cast<float>(step));
        }
        if (m_frameError.IsOk() && Published()) {
            m_currentStage = Stage::PostUpdate;
            Invoke(Stage::PostUpdate, static_cast<float>(step));
        }
        if (m_frameError.IsOk() && Published() && m_stepCommit.onSeal) {
            // The owner can still reject this step. Clock, input and the
            // published prefix are unchanged until it accepts the candidate.
            m_inCommitBoundary = true;
            const Result<void> sealed = m_stepCommit.onSeal.Invoke(attemptTick);
            m_inCommitBoundary = false;
            if (!sealed) {
                report.sealRejected = true;
                AbortFrame(sealed.GetError());
            }
        }
        if (!m_frameError.IsOk() || !Published()) {
            m_tick = prevTick;
            m_timeScale = prevTimeScale;
            m_frameTime.timeScale = m_timeScale.TimeScale();
            m_frameTime.hitstopActive = wasHitstop || m_timeScale.IsHitstopActive();
            const Error stepErr = !m_frameError.IsOk() ? m_frameError : Fail(ErrorCode::Canceled, "shutdown");
            const Stage failStage = !m_frameError.IsOk() ? m_failedStage : m_currentStage;
            report.hasError = true;
            report.failedStage = failStage;
            report.failedAttemptTick = attemptTick;
            report.firstError = stepErr;
            if (m_stepCommit.onRollback) {
                m_inCommitBoundary = true;
                m_stepCommit.onRollback.Invoke(prevTick, failStage, stepErr);
                m_inCommitBoundary = false;
            }
            if (m_deferredShutdown) {
                m_deferredShutdown = false;
                Shutdown();
            }
            break;
        }
        if (realtime && !suppressed) {
            m_accumulatorTicks -= stepTicks;
        }
        m_committedTick = attemptTick;
        ++report.committedSteps;
        m_frameTime.interpolationAlpha = ComputeInterpolationAlpha();
        if (m_stepCommit.onCommit) {
            m_inCommitBoundary = true;
            m_stepCommit.onCommit.Invoke(attemptTick);
            m_inCommitBoundary = false;
            if (m_deferredShutdown) {
                m_deferredShutdown = false;
                Shutdown();
            }
        }
        if (realtime && Published() && m_timeScale.IsHitstopActive()) {
            // Hitstop triggered during this fixed step: halt remaining substeps
            // in this frame and discard unexecuted whole-step backlog so resume has no catch-up spike.
            const uint64_t remainderTicks = m_accumulatorTicks % stepTicks;
            const uint64_t substepDropTicks = m_accumulatorTicks - remainderTicks;
            if (substepDropTicks > 0) {
                AddDroppedTicks(substepDropTicks);
                report.substepDroppedTicks += substepDropTicks;
            }
            m_accumulatorTicks = remainderTicks;
            m_frameTime.interpolationAlpha = ComputeInterpolationAlpha();
            m_frameTime.visualDt = 0.0f;
            m_frameTime.hitstopActive = true;
            wasHitstop = true;
            report.wasHitstop = true;
            break;
        }
    }
    const double simEndSec = m_host.clock ? m_host.clock->NowMonotonicSeconds() : 0.0;
    if (realtime && !suppressed && !wasHitstop && m_timeScale.TimeScale() > 0.0 && !m_timeScale.IsHitstopActive() &&
        Published() && m_frameError.IsOk() && m_accumulatorTicks >= stepTicks) {
        const uint64_t remainderTicks = m_accumulatorTicks % stepTicks;
        const uint64_t substepDropTicks = m_accumulatorTicks - remainderTicks;
        AddDroppedTicks(substepDropTicks);
        report.substepDroppedTicks = substepDropTicks;
        m_accumulatorTicks = remainderTicks;
    }
    m_frameTime.interpolationAlpha = ComputeInterpolationAlpha();
    m_frameTime.timeScale = m_timeScale.TimeScale();
    m_frameTime.hitstopActive = wasHitstop || m_timeScale.IsHitstopActive();
    const float displayDelta = (realtime && wasHitstop) ? 0.0f : frameDelta;
    double renderStartSec = 0.0;
    double renderEndSec = 0.0;
    if (m_frameError.IsOk() && Published()) {
        m_currentStage = Stage::Update;
        Invoke(Stage::Update, displayDelta);
        if (!m_config.headless && m_frameError.IsOk() && Published()) {
            renderStartSec = m_host.clock ? m_host.clock->NowMonotonicSeconds() : 0.0;
            m_currentStage = Stage::Extract;
            Invoke(Stage::Extract, displayDelta);
            if (m_frameError.IsOk() && Published()) {
                m_currentStage = Stage::Render;
                Invoke(Stage::Render, displayDelta);
            }
            renderEndSec = m_host.clock ? m_host.clock->NowMonotonicSeconds() : 0.0;
        }
        if (m_frameError.IsOk() && Published()) {
            m_currentStage = Stage::Last;
            Invoke(Stage::Last, displayDelta);
        }
    }
    if (m_runtime) {
        const double frameEndSec = m_host.clock ? m_host.clock->NowMonotonicSeconds() : 0.0;
        const uint64_t simUs = ElapsedMicros(simStartSec, simEndSec);
        const uint64_t renderUs = ElapsedMicros(renderStartSec, renderEndSec);
        const uint64_t totalUs = ElapsedMicros(frameStartSec, frameEndSec);
        m_runtime->frameTiming.Record(simUs, renderUs, totalUs, report.committedSteps, report.wasHitstop);
    }
    report.endTick = m_tick;
    report.endAccumulatorTicks = m_accumulatorTicks;
    if (!report.hasError) {
        if (!m_frameError.IsOk()) {
            report.hasError = true;
            report.failedStage = m_failedStage;
            report.failedAttemptTick = m_tick;
            report.firstError = m_frameError;
        } else if (!Published()) {
            report.hasError = true;
            report.failedStage = m_currentStage;
            report.failedAttemptTick = m_tick;
            report.firstError = Fail(ErrorCode::Canceled, "shutdown");
        }
    }
    if (m_failedSystem) {
        report.failedRegistration = m_failedSystem->registrationId;
        report.failedPhase = m_failedSystem->phase;
        m_failedSystem = nullptr;
    }
    m_lastFrame = report;

    const Error frameErr = m_frameError;
    m_frameError = {};
    m_frame = false;
    Leave();
    if (!frameErr.IsOk()) {
        return frameErr;
    }
    if (!Published()) {
        return Fail(ErrorCode::Canceled, "shutdown");
    }
    return {};
}
} // namespace nova
