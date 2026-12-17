#pragma once
#include "graph.hpp"
#include "host.hpp"
#include "jobs.hpp"
#include <atomic>
#include <utility>

namespace nova {
class ServiceRegistry;
class EffectScope {
public:
    using CleanupFn = Callback<void()>;
    EffectScope() = default;
    explicit EffectScope(size_t limit) : m_limit(limit) {}
    ~EffectScope() {
        DisposeAll();
    }
    EffectScope(const EffectScope&) = delete;
    EffectScope& operator=(const EffectScope&) = delete;
    [[nodiscard]] Result<void> Track(CleanupFn fn);
    void DisposeAll();
    size_t TrackedCount() const {
        return m_count;
    }

private:
    friend class ServiceRegistry;
    friend class PluginContext;
    struct Entry {
        CleanupFn callback;
        ServiceRegistry* services = nullptr;
        uint64_t key = 0;
        uint64_t generation = 0;
    };
    bool HasSpace() const {
        return !m_disposing && m_count < m_limit && m_count < m_entries.Size();
    }
    FixedArray<Entry, 16> m_entries;
    size_t m_limit = 16;
    size_t m_count = 0;
    bool m_disposing = false;
};

// Assembly thread only. Type addresses are private process-local keys, never persistent IDs.
// A registry must outlive each owning scope. Erase returns the previous generation's effects to its scope.
class ServiceRegistry {
public:
    ServiceRegistry() : m_services(m_heap.Context()) {}
    template <class T> [[nodiscard]] Result<void> Register(T* service, EffectScope& scope) {
        return RegisterRaw(Key<T>(), service, scope);
    }
    template <class T> T* Find() const {
        if (m_locked) {
            return nullptr;
        }
        const Binding* entry = m_services.Find(Key<T>());
        return entry ? static_cast<T*>(entry->service) : nullptr;
    }
    template <class T> bool Erase() {
        return !m_locked && m_services.TryRemove(Key<T>());
    }
    void LockForRuntime() {
        m_locked = true;
    }
    void UnlockForShutdown() {
        m_locked = false;
    }
    size_t Count() const {
        return m_services.Size();
    }

private:
    friend class EffectScope;
    struct Binding {
        void* service = nullptr;
        uint64_t generation = 0;
    };
    template <class T> static uint64_t Key() {
        static const unsigned char type = 0;
        return reinterpret_cast<uintptr_t>(&type);
    }
    Result<void> RegisterRaw(uint64_t key, void* service, EffectScope& owner);
    void Remove(uint64_t key, uint64_t generation);
    HeapAllocator m_heap;
    FlatHashMap<uint64_t, Binding> m_services;
    bool m_locked = false;
    uint64_t m_next = 0;
};

class EngineApp;
// Scene §4. Numeric priorities apply only within one phase.
enum class FixedPhase : uint8_t {
    Decision,
    PrepareCommands,
    Motion,
    StructuralCommit,
    Hierarchy,
    GatherInputs,
    Simulate,
    ApplyResults
};

class PluginContext {
public:
    ServiceRegistry& Services();
    EffectScope& Scope() {
        return m_scope;
    }
    // Legacy FixedUpdate registrations are decision callbacks.
    [[nodiscard]] Result<void> RegisterStageSystem(Stage stage, StringView name, Callback<void(float)> cb,
                                                   int32_t order = 0);
    // Only one structural commit. Each later phase requires its immediate predecessor at assembly.
    [[nodiscard]] Result<void> RegisterFixedSystem(FixedPhase phase, StringView name, Callback<void(float)> cb,
                                                  int32_t order = 0);
    // Unique fixed-step final confirmation point (and optional step-abort rollback hook).
    // onCommit(committedTick) runs only after ALL First, FixedUpdate, and PostUpdate callbacks
    // return with no frame error and Published() == true, after m_tick and accumulator deduction
    // are finalized. Must be allocation-free and infallible.
    // onRollback(committedTick, failedStage, firstError) runs if a fixed step fails or is
    // interrupted by Shutdown, after CurrentTick() is restored to committedTick.
    [[nodiscard]] Result<void> RegisterFixedStepCommit(Callback<void(uint64_t)> onCommit,
                                                       Callback<void(uint64_t, Stage, Error)> onRollback = {});
    [[nodiscard]] Result<void> SubscribeControlEvent(StringName eventId, Callback<void(Span<const uint8_t>)> cb);
    void CancelStartup();

private:
    friend class EngineApp;
    Result<void> Register(Stage stage, FixedPhase phase, StringView name, Callback<void(float)> cb, int32_t order);
    PluginContext(EngineApp& app, EffectScope& scope) : m_app(app), m_scope(scope) {}
    EngineApp& m_app;
    EffectScope& m_scope;
};

class IPlugin {
public:
    virtual ~IPlugin() = default;
    // Descriptor names and dependencies remain immutable through destruction.
    virtual StringView Name() const = 0;
    virtual Span<const StringView> Dependencies() const {
        return {};
    }
    virtual Result<void> Build(PluginContext& ctx) = 0;
    virtual void Shutdown(PluginContext&) {}
};
struct EngineConfig {
    double fixedDeltaSeconds = 1.0 / 60.0;
    double maxFrameDelta = 0.25;
    uint32_t maxSubSteps = 4;
    bool headless = false;
    unsigned workers = 0;
};
class ModuleGraph {
public:
    [[nodiscard]] Result<void> Add(IPlugin& plugin);
    [[nodiscard]] Result<jobs::Plan> Sort(jobs::Chain& diagnostic) const;
    static uint64_t StableId(StringView name) {
        return Fnv1a64(name);
    }
    unsigned Count() const {
        return m_count;
    }

private:
    FixedArray<jobs::System, jobs::kMaxNodes> m_systems;
    unsigned m_count = 0;
};

struct StageSystemEntry {
    String name;
    Stage stage = Stage::First;
    int32_t order = 0;
    Callback<void(float)> callback;
    uint64_t registrationId = 0;
    FixedPhase phase = FixedPhase::Decision;
};
struct ControlEntry {
    StringName eventId;
    Callback<void(Span<const uint8_t>)> callback;
};

inline constexpr uint64_t kTicksPerSecond = UINT64_C(144000000000000);

struct FrameReport {
    uint64_t startTick = 0;
    uint64_t endTick = 0;
    uint32_t requestedSteps = 0;
    uint32_t committedSteps = 0;
    uint64_t beginAccumulatorTicks = 0;
    uint64_t inputTicks = 0;
    uint64_t endAccumulatorTicks = 0;
    uint64_t clampDroppedTicks = 0;
    uint64_t substepDroppedTicks = 0;
    double droppedOverflowSeconds = 0.0;
    bool realtime = false;
    bool suppressed = false;
    bool hasError = false;
    Stage failedStage = Stage::First;
    uint64_t failedAttemptTick = 0;
    Error firstError{};
};

// Owner-thread control plane. A token can cross threads only while the host retains this app.
// Stop producers, retry Shutdown after the last Leave, then destroy the app and host in that order.
class EngineApp {
public:
    explicit EngineApp(const EngineConfig& config = {}) : m_config(config) {}
    ~EngineApp();
    [[nodiscard]] Result<void> Inject(pal::PlatformHostServices host);
    [[nodiscard]] Result<void> AddPlugin(Unique<IPlugin> plugin);
    [[nodiscard]] Result<void> Initialize();
    [[nodiscard]] Result<void> Tick(double realDeltaSeconds);
    [[nodiscard]] Result<void> StepFixedTicks(uint32_t count);
    void AbortFrame(Error error);
    void Shutdown();
    [[nodiscard]] bool Stopped() const {
        return m_state == State::Idle;
    }
    [[nodiscard]] bool Published() const {
        return m_state == State::Live;
    }
    uint64_t CurrentTick() const {
        return m_tick;
    }
    uint64_t FixedStepTicks() const {
        return m_stepTicks;
    }
    uint64_t PendingBacklogTicks() const {
        return m_accumulatorTicks;
    }
    double PendingBacklogSeconds() const;
    double DroppedBacklogSeconds() const;
    const FrameReport& LastFrameReport() const {
        return m_lastFrame;
    }
    uint64_t Token() const {
        return m_epoch.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool TryEnter(uint64_t token);
    void Leave();
    void Emit(StringName id, Span<const uint8_t> payload = {});
    const jobs::Chain& Diagnostic() const {
        return m_chain;
    }
    size_t Effects() const;
    size_t Services() const {
        return m_services.Count();
    }
    jobs::JobSystem& Jobs() {
        return m_jobs;
    }
    const ServiceRegistry& Registry() const {
        return m_services;
    }

private:
    friend class PluginContext;
    struct FixedStepCommitEntry {
        Callback<void(uint64_t)> onCommit;
        Callback<void(uint64_t, Stage, Error)> onRollback;
    };
    enum class State { Idle, Building, Live, Draining, Disposing };
    static constexpr uint32_t kClosed = uint32_t{1} << 31;
    void Unwind();
    void Invoke(Stage stage, float dt);
    void AddDroppedTicks(uint64_t ticks);
    Result<void> Frame(uint32_t count, double dt);
    EngineConfig m_config;
    pal::PlatformHostServices m_host;
    ModuleGraph m_graph;
    jobs::Chain m_chain;
    jobs::Plan m_plan;
    ServiceRegistry m_services;
    FixedArray<Unique<IPlugin>, jobs::kMaxNodes> m_plugins;
    FixedArray<EffectScope, jobs::kMaxNodes> m_scopes;
    FixedArray<StageSystemEntry, 64> m_stages;
    FixedArray<ControlEntry, 64> m_events;
    FixedArray<StageSystemEntry*, 64> m_schedule;
    FixedArray<Span<StageSystemEntry*>, 7> m_stageRanges;
    FixedStepCommitEntry m_stepCommit{};
    unsigned m_registered = 0;
    unsigned m_subscribed = 0;
    unsigned m_built = 0;
    uint64_t m_tick = 0;
    uint64_t m_accumulatorTicks = 0;
    uint64_t m_stepTicks = 0;
    uint64_t m_maxFrameTicks = 0;
    uint64_t m_lifecycleRevision = 0;
    uint64_t m_droppedWholeSeconds = 0;
    uint64_t m_droppedSubSecondTicks = 0;
    double m_droppedOverflowSeconds = 0.0;
    FrameReport m_lastFrame{};
    State m_state = State::Idle;
    Stage m_currentStage = Stage::First;
    Stage m_failedStage = Stage::First;
    bool m_cancel = false;
    bool m_frame = false;
    bool m_inCommitBoundary = false;
    bool m_wasPaused = false;
    Error m_frameError{};
    std::atomic<uint64_t> m_epoch{0};
    std::atomic<uint32_t> m_gate{kClosed};
    jobs::JobSystem m_jobs;
};
} // namespace nova
