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
Result<void> ServiceRegistry::RegisterRaw(uint64_t key, void* service, EffectScope& owner) {
    if (m_locked) {
        return Fail(ErrorCode::InvalidState, "runtime");
    }
    if (!service) {
        return Fail(ErrorCode::InvalidArgument, "service");
    }
    if (m_services.Contains(key)) {
        return Fail(ErrorCode::AlreadyExists, "service");
    }
    if (!owner.HasSpace() || m_next == UINT64_MAX) {
        return Fail(ErrorCode::OutOfCapacity, "cleanup");
    }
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
void ServiceRegistry::Remove(uint64_t key, uint64_t generation) {
    const Binding* found = m_services.Find(key);
    if (found && found->generation == generation) {
        (void)m_services.TryRemove(key);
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
                                                    Callback<void(uint64_t, Stage, Error)> onRollback) {
    if (m_app.m_state != EngineApp::State::Building || m_app.m_cancel) {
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
    m_app.m_stepCommit = {std::move(onCommit), std::move(onRollback)};
    return {};
}
Result<void> PluginContext::Register(Stage stage, FixedPhase phase, StringView name, Callback<void(float)> cb,
                                    int32_t order) {
    if (m_app.m_state != EngineApp::State::Building || m_app.m_cancel) {
        return Fail(ErrorCode::InvalidState, "stage registration");
    }
    if (!cb || name.IsEmpty() || name.ContainsEmbeddedNul() || !name.CheckUtf8().IsValid() ||
        static_cast<unsigned>(stage) > 6 || phase > FixedPhase::ApplyResults) {
        return Fail(ErrorCode::InvalidArgument, "stage");
    }
    if (m_app.m_registered == m_app.m_stages.Size()) {
        return Fail(ErrorCode::OutOfCapacity, "stage");
    }
    if (!m_scope.HasSpace()) {
        return Fail(ErrorCode::OutOfCapacity, "effects");
    }
    String copy(MakeAllocatorContext(*m_app.m_host.memory));
    if (!copy.TryAssign(name)) {
        return Fail(ErrorCode::OutOfMemory, "stage name");
    }
    StageSystemEntry& slot = m_app.m_stages[m_app.m_registered];
    Result<void> status = m_scope.Track({ClearStage, &slot});
    if (!status) {
        return status;
    }
    slot = {std::move(copy), stage, order, std::move(cb), ++m_app.m_registered, phase};
    return {};
}
Result<void> PluginContext::SubscribeControlEvent(StringName eventId, Callback<void(Span<const uint8_t>)> cb) {
    if (m_app.m_state != EngineApp::State::Building || m_app.m_cancel) {
        return Fail(ErrorCode::InvalidState, "event registration");
    }
    if (!eventId.IsValid() || !cb) {
        return Fail(ErrorCode::InvalidArgument, "event");
    }
    if (m_app.m_subscribed == m_app.m_events.Size()) {
        return Fail(ErrorCode::OutOfCapacity, "events");
    }
    ControlEntry& slot = m_app.m_events[m_app.m_subscribed];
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
    m_plan = plan.Value();
    m_cancel = false;
    m_state = State::Building;
    m_tick = 0;
    m_accumulatorTicks = 0;
    m_stepTicks = SecondsToTicks(m_config.fixedDeltaSeconds);
    if (m_stepTicks == 0) {
        m_stepTicks = 1;
    }
    m_maxFrameTicks = SecondsToTicks(m_config.maxFrameDelta);
    m_droppedWholeSeconds = 0;
    m_droppedSubSecondTicks = 0;
    m_droppedOverflowSeconds = 0.0;
    m_lastFrame = {};
    m_stepCommit = {};
    m_wasPaused = m_host.lifecycle->Paused();
    m_lifecycleRevision = m_host.lifecycle->Revision();
    for (; m_built < m_plan.count; ++m_built) {
        const unsigned i = m_plan.order[m_built];
        PluginContext ctx(*this, m_scopes[i]);
        Result<void> status = m_plugins[i]->Build(ctx);
        if (!status || m_cancel) {
            m_state = State::Disposing;
            m_scopes[i].DisposeAll();
            Unwind();
            return status ? Result<void>(Fail(ErrorCode::Canceled, "startup")) : status;
        }
    }
    Result<void> barriers = ValidateBarriers(m_stages.AsSpan().Subspan(0, m_registered));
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
        StageSystemEntry* entry = &m_stages[i];
        unsigned j = i;
        while (j && RunsAfter(*m_schedule[j - 1], *entry)) {
            m_schedule[j] = m_schedule[j - 1];
            --j;
        }
        m_schedule[j] = entry;
    }
    for (unsigned first = 0; first < m_registered;) {
        const Stage stage = m_schedule[first]->stage;
        unsigned end = first + 1;
        while (end < m_registered && m_schedule[end]->stage == stage) {
            ++end;
        }
        m_stageRanges[static_cast<unsigned>(stage)] = m_schedule.AsSpan().Subspan(first, end - first);
        first = end;
    }
    m_services.LockForRuntime();
    m_state = State::Live;
    m_epoch.fetch_add(1, std::memory_order_release);
    m_gate.store(0, std::memory_order_release);
    return {};
}
void EngineApp::Unwind() {
    m_state = State::Disposing;
    m_services.UnlockForShutdown();
    while (m_built) {
        const unsigned i = m_plan.order[--m_built];
        PluginContext ctx(*this, m_scopes[i]);
        m_plugins[i]->Shutdown(ctx);
        m_scopes[i].DisposeAll();
    }
    m_subscribed = 0;
    m_registered = 0;
    m_stepCommit = {};
    m_schedule.Fill(nullptr);
    m_stageRanges.Fill({});
    m_state = State::Idle;
}
void EngineApp::Shutdown() {
    if (m_state == State::Building) {
        m_cancel = true;
        return;
    }
    if (m_state == State::Live) {
        m_state = State::Draining;
        m_gate.fetch_or(kClosed, std::memory_order_acq_rel);
        m_jobs.Close();
    }
    if (m_state != State::Draining || m_gate.load(std::memory_order_acquire) != kClosed) {
        return;
    }
    if (m_jobs.Stop()) {
        Unwind();
    }
}
bool EngineApp::TryEnter(uint64_t token) {
    uint32_t count = m_gate.load(std::memory_order_acquire);
    while (count < kClosed - 1) {
        if (m_gate.compare_exchange_weak(count, count + 1, std::memory_order_acq_rel)) {
            if (Token() == token) {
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
    size_t count = 0;
    for (unsigned i = 0; i < m_graph.Count(); ++i) {
        count += m_scopes[i].TrackedCount();
    }
    return count;
}
void EngineApp::Emit(StringName id, Span<const uint8_t> payload) {
    if (!TryEnter(Token())) {
        return;
    }
    for (unsigned i = 0; i < m_subscribed && Published(); ++i) {
        if (m_events[i].eventId == id) {
            m_events[i].callback.Invoke(payload);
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
    m_inCommitBoundary = false;

    m_host.lifecycle->PumpControl();
    m_host.io->Pump();

    const double step = m_config.fixedDeltaSeconds;
    const bool realtime = dt >= 0;
    FrameReport report{};
    report.startTick = m_tick;
    report.endTick = m_tick;
    report.beginAccumulatorTicks = m_accumulatorTicks;
    report.endAccumulatorTicks = m_accumulatorTicks;
    report.realtime = realtime;

    if (!Published()) {
        const Error shutErr = Fail(ErrorCode::Canceled, "shutdown");
        report.hasError = true;
        report.failedStage = Stage::First;
        report.failedAttemptTick = m_tick;
        report.firstError = shutErr;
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
    uint64_t addedTicks = 0;
    bool accOverflow = false;
    if (realtime && !suppressed) {
        if (dt > m_config.maxFrameDelta) {
            const uint64_t maxTicks = m_maxFrameTicks;
            if (dt <= kMaxExactDeltaSeconds) {
                inputTicks = SecondsToTicks(dt);
                clampDropTicks = inputTicks > maxTicks ? (inputTicks - maxTicks) : 0;
                addedTicks = inputTicks - clampDropTicks;
            } else {
                clampOverflowSec = dt - m_config.maxFrameDelta;
                addedTicks = maxTicks;
                inputTicks = maxTicks;
            }
            dt = m_config.maxFrameDelta;
        } else {
            inputTicks = SecondsToTicks(dt);
            addedTicks = inputTicks;
        }
        if (addedTicks > UINT64_MAX - m_accumulatorTicks) {
            accOverflow = true;
        } else {
            const uint64_t candidateAcc = m_accumulatorTicks + addedTicks;
            const uint64_t available = candidateAcc / stepTicks;
            count = available < m_config.maxSubSteps ? static_cast<uint32_t>(available) : m_config.maxSubSteps;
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
        m_lastFrame = report;
        m_frameError = {};
        m_frame = false;
        Leave();
        return ovErr;
    }
    if (realtime && !suppressed) {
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

    for (uint32_t i = 0; i < count && Published() && m_frameError.IsOk(); ++i) {
        const uint64_t prevTick = m_tick;
        ++m_tick;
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
        if (!m_frameError.IsOk() || !Published()) {
            m_tick = prevTick;
            const Error stepErr = !m_frameError.IsOk() ? m_frameError : Fail(ErrorCode::Canceled, "shutdown");
            const Stage failStage = !m_frameError.IsOk() ? m_failedStage : m_currentStage;
            report.hasError = true;
            report.failedStage = failStage;
            report.failedAttemptTick = prevTick + 1;
            report.firstError = stepErr;
            if (m_stepCommit.onRollback) {
                m_inCommitBoundary = true;
                m_stepCommit.onRollback.Invoke(prevTick, failStage, stepErr);
                m_inCommitBoundary = false;
            }
            break;
        }
        if (realtime && !suppressed) {
            m_accumulatorTicks -= stepTicks;
        }
        ++report.committedSteps;
        if (m_stepCommit.onCommit) {
            m_inCommitBoundary = true;
            m_stepCommit.onCommit.Invoke(m_tick);
            m_inCommitBoundary = false;
        }
    }
    if (realtime && !suppressed && Published() && m_frameError.IsOk() && m_accumulatorTicks >= stepTicks) {
        const uint64_t remainderTicks = m_accumulatorTicks % stepTicks;
        const uint64_t substepDropTicks = m_accumulatorTicks - remainderTicks;
        AddDroppedTicks(substepDropTicks);
        report.substepDroppedTicks = substepDropTicks;
        m_accumulatorTicks = remainderTicks;
    }
    const float frameDelta = dt < 0 ? 0 : static_cast<float>(dt);
    if (m_frameError.IsOk() && Published()) {
        m_currentStage = Stage::Update;
        Invoke(Stage::Update, frameDelta);
        if (!m_config.headless && m_frameError.IsOk() && Published()) {
            m_currentStage = Stage::Extract;
            Invoke(Stage::Extract, frameDelta);
            if (m_frameError.IsOk() && Published()) {
                m_currentStage = Stage::Render;
                Invoke(Stage::Render, frameDelta);
            }
        }
        if (m_frameError.IsOk() && Published()) {
            m_currentStage = Stage::Last;
            Invoke(Stage::Last, frameDelta);
        }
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
