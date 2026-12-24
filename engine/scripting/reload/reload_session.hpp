#pragma once

// RELOAD-03 / HOT-01 / HOT-02: transactional multi-program swap, call drain,
// tick-boundary commit, state migration and callback revocation. Programs are
// immutable candidate objects prepared by a VM/runtime adapter through
// ProgramFactory; the reload layer owns atomically swapped active bindings.

#include "dependency_graph.hpp"
#include "state_schema.hpp"

namespace nova::reload {

class IReloadProgram {
public:
    virtual ~IReloadProgram() = default;
    [[nodiscard]] virtual ProgramId Id() const noexcept = 0;
    [[nodiscard]] virtual const StateSchema& Schema() const noexcept = 0;
    [[nodiscard]] virtual bool SupportsMethod(const MethodSignature& signature) const noexcept = 0;
    // Candidate binding step (UI/DOM/signal/binding validation). Called for
    // every candidate in the closure before any live swap.
    [[nodiscard]] virtual Result<void> Bind(ReloadDiagnostic& diagnostic) noexcept = 0;
    [[nodiscard]] virtual Result<int32_t> Invoke(StateInstance& state, const MethodSignature& signature,
                                                int32_t argument, ReloadDiagnostic& diagnostic) noexcept = 0;
};

struct ProgramFactory {
    void* context = nullptr;
    Result<Unique<IReloadProgram>> (*prepare)(void* context, ProgramId program, uint64_t candidateVersion,
                                              ReloadDiagnostic& diagnostic) noexcept = nullptr;
};

struct InstanceHandle {
    uint32_t index = 0;
    uint64_t generation = 0;

    [[nodiscard]] bool IsValid() const noexcept { return index != 0 && generation != 0; }
    bool operator==(const InstanceHandle& other) const noexcept = default;
};

class ReloadSession;

// Explicit call-drain lease. While any lease is active (or while a call or
// callback dispatch is executing), CommitPrepared rejects as in-flight.
class CallLease {
public:
    CallLease() noexcept = default;
    ~CallLease();
    CallLease(const CallLease&) = delete;
    CallLease& operator=(const CallLease&) = delete;
    CallLease(CallLease&& other) noexcept;
    CallLease& operator=(CallLease&& other) noexcept;
    void End() noexcept;
    [[nodiscard]] bool Active() const noexcept { return m_owner != nullptr; }

private:
    friend class ReloadSession;
    ReloadSession* m_owner = nullptr;
    uint32_t m_instanceIndex = 0;
    uint64_t m_instanceGeneration = 0;
};

class ReloadSession {
public:
    explicit ReloadSession(AllocatorContext allocator) noexcept;
    ~ReloadSession();
    ReloadSession(const ReloadSession&) = delete;
    ReloadSession& operator=(const ReloadSession&) = delete;

    [[nodiscard]] Result<void> RegisterProgram(Unique<IReloadProgram> program,
                                               ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<InstanceHandle> CreateInstance(ProgramId program,
                                                        ReloadDiagnostic* diagnostic = nullptr) noexcept;

    // Computes the dependency closure (RELOAD-01 pre-check) and prepares/binds
    // every program in the closure before staging migration.
    [[nodiscard]] Result<void> PrepareFromClosure(const DependencyGraph& graph,
                                                  Span<const ModuleId> changedModules,
                                                  const ProgramFactory& factory,
                                                  ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> PreparePrograms(Span<const ProgramId> programs, const ProgramFactory& factory,
                                               ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> CommitPrepared(uint64_t nextTick,
                                              ReloadDiagnostic* diagnostic = nullptr) noexcept;
    void CancelPrepared() noexcept;

    [[nodiscard]] Result<int32_t> Call(InstanceHandle instance, const MethodSignature& method, int32_t argument,
                                       ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> BeginCall(InstanceHandle instance, CallLease& lease,
                                         ReloadDiagnostic* diagnostic = nullptr) noexcept;

    [[nodiscard]] Result<uint64_t> ConnectCallback(EventId event, InstanceHandle receiver,
                                                   const MethodSignature& method,
                                                   ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<uint32_t> DispatchCallback(EventId event, int32_t argument,
                                                    ReloadDiagnostic* diagnostic = nullptr) noexcept;

    [[nodiscard]] Result<void> BeginTick(ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> EndTick(ReloadDiagnostic* diagnostic = nullptr) noexcept;

    [[nodiscard]] const StateInstance* InstanceState(InstanceHandle instance) const noexcept;
    [[nodiscard]] const StateSchema* ActiveSchema(ProgramId program) const noexcept;
    [[nodiscard]] uint64_t ProgramVersion(ProgramId program) const noexcept;
    [[nodiscard]] uint32_t ActiveProgramCount() const noexcept;
    [[nodiscard]] bool HasPrepared() const noexcept { return m_hasPrepared; }
    [[nodiscard]] uint32_t PreparedProgramCount() const noexcept;
    [[nodiscard]] uint32_t ActiveCallbackCount() const noexcept;
    [[nodiscard]] bool IsCallbackActive(uint64_t subscriptionId) const noexcept;
    [[nodiscard]] uint64_t ActiveCallbackId(EventId event, InstanceHandle receiver, MethodId method) const noexcept;
    [[nodiscard]] uint64_t RevokedCallbackCount() const noexcept { return m_revokedCallbacks; }
    [[nodiscard]] uint64_t CanceledBatchCount() const noexcept { return m_canceledBatches; }
    [[nodiscard]] uint64_t FailedCommitCount() const noexcept { return m_failedCommits; }
    [[nodiscard]] uint32_t InFlightCalls() const noexcept { return m_inFlight; }
    [[nodiscard]] bool AtTickBoundary() const noexcept { return !m_inTick; }
    [[nodiscard]] bool InTick() const noexcept { return m_inTick; }
    [[nodiscard]] uint64_t CurrentTick() const noexcept { return m_tick; }
    [[nodiscard]] const MigrationStats& LastMigrationStats() const noexcept { return m_lastMigrationStats; }

private:
    friend class CallLease;

    struct ProgramRecord {
        bool used = false;
        ProgramId id = 0;
        uint64_t version = 0;
        Unique<IReloadProgram> program;

        ProgramRecord() noexcept = default;
        ProgramRecord(ProgramRecord&&) noexcept = default;
        ProgramRecord& operator=(ProgramRecord&&) noexcept = default;
        ProgramRecord(const ProgramRecord&) = delete;
        ProgramRecord& operator=(const ProgramRecord&) = delete;
    };
    struct InstanceRecord {
        bool used = false;
        uint64_t generation = 0;
        ProgramId program = 0;
        StateInstance state;

        explicit InstanceRecord(AllocatorContext allocator) noexcept : state(allocator) {}
        InstanceRecord(InstanceRecord&&) noexcept = default;
        InstanceRecord& operator=(InstanceRecord&&) noexcept = default;
        InstanceRecord(const InstanceRecord&) = delete;
        InstanceRecord& operator=(const InstanceRecord&) = delete;
    };
    struct Subscription {
        uint64_t id = 0;
        EventId event = 0;
        uint32_t instanceIndex = 0;
        uint64_t instanceGeneration = 0;
        MethodSignature method{};
        uint64_t programVersion = 0;
    };
    struct PreparedProgram {
        ProgramId id = 0;
        uint64_t version = 0;
        Unique<IReloadProgram> program;

        PreparedProgram() noexcept = default;
        PreparedProgram(PreparedProgram&&) noexcept = default;
        PreparedProgram& operator=(PreparedProgram&&) noexcept = default;
        PreparedProgram(const PreparedProgram&) = delete;
        PreparedProgram& operator=(const PreparedProgram&) = delete;
    };
    struct StagedState {
        uint32_t instanceIndex = 0;
        StateInstance state;

        explicit StagedState(AllocatorContext allocator) noexcept : state(allocator) {}
        StagedState(StagedState&&) noexcept = default;
        StagedState& operator=(StagedState&&) noexcept = default;
        StagedState(const StagedState&) = delete;
        StagedState& operator=(const StagedState&) = delete;
    };

    [[nodiscard]] ProgramRecord* FindProgram(ProgramId program) noexcept;
    [[nodiscard]] const ProgramRecord* FindProgram(ProgramId program) const noexcept;
    [[nodiscard]] InstanceRecord* FindInstance(InstanceHandle instance) noexcept;
    [[nodiscard]] const InstanceRecord* FindInstance(InstanceHandle instance) const noexcept;
    void ReleaseCall(uint32_t instanceIndex, uint64_t instanceGeneration) noexcept;
    void ClearPrepared() noexcept;
    [[nodiscard]] Error Fail(ReloadDiagnostic* diagnostic, ErrorCode code, ReloadPhase phase,
                             const char* message, ProgramId program = 0, uint64_t fieldId = 0,
                             StringView detail = {}) noexcept;
    [[nodiscard]] const PreparedProgram* FindPrepared(ProgramId program) const noexcept;

    AllocatorContext m_allocator;
    Array<ProgramRecord> m_programs;
    Array<InstanceRecord> m_instances;
    Array<Subscription> m_subscriptions;
    Array<PreparedProgram> m_preparedPrograms;
    Array<StagedState> m_stagedStates;
    Array<Subscription> m_stagedSubscriptions;
    bool m_hasPrepared = false;
    uint64_t m_stagedRevoked = 0;
    uint64_t m_stagedNextSubscriptionId = 1;
    MigrationStats m_stagedStats{};
    MigrationStats m_lastMigrationStats{};
    uint64_t m_nextSubscriptionId = 1;
    uint64_t m_revokedCallbacks = 0;
    uint32_t m_inFlight = 0;
    bool m_inTick = false;
    uint64_t m_tick = 0;
    uint64_t m_canceledBatches = 0;
    uint64_t m_failedCommits = 0;
};

// RAII rollback guard for a prepared reload batch. If a reload workflow is
// interrupted or returns early before Commit(), the guard cancels the staged
// batch on scope exit so live programs, instance states, and callback
// subscriptions remain untouched with zero leaked staging allocations.
class PreparedBatchGuard {
public:
    PreparedBatchGuard() noexcept = default;
    explicit PreparedBatchGuard(ReloadSession& session) noexcept
        : m_session(session.HasPrepared() ? &session : nullptr) {}
    ~PreparedBatchGuard() { Cancel(); }
    PreparedBatchGuard(const PreparedBatchGuard&) = delete;
    PreparedBatchGuard& operator=(const PreparedBatchGuard&) = delete;
    PreparedBatchGuard(PreparedBatchGuard&& other) noexcept : m_session(other.m_session) {
        other.m_session = nullptr;
    }
    PreparedBatchGuard& operator=(PreparedBatchGuard&& other) noexcept {
        if (this != &other) {
            Cancel();
            m_session = other.m_session;
            other.m_session = nullptr;
        }
        return *this;
    }

    void Arm(ReloadSession& session) noexcept {
        if (m_session == &session) {
            if (!session.HasPrepared()) {
                m_session = nullptr;
            }
            return;
        }
        Cancel();
        m_session = session.HasPrepared() ? &session : nullptr;
    }

    [[nodiscard]] bool Active() const noexcept { return m_session != nullptr && m_session->HasPrepared(); }

    [[nodiscard]] Result<void> Commit(uint64_t nextTick, ReloadDiagnostic* diagnostic = nullptr) noexcept {
        if (m_session == nullptr) {
            if (diagnostic != nullptr) {
                SetDiagnostic(*diagnostic, ErrorCode::NotFound, ReloadPhase::Commit,
                              StringView("no guarded prepared batch to commit"));
                return Result<void>::Failure(diagnostic->error);
            }
            return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("Reload"),
                                               StringView("no guarded prepared batch to commit"), 0});
        }
        Result<void> committed = m_session->CommitPrepared(nextTick, diagnostic);
        if (committed) {
            m_session = nullptr;
        }
        return committed;
    }

    void Cancel() noexcept {
        if (m_session != nullptr) {
            ReloadSession* session = m_session;
            m_session = nullptr;
            session->CancelPrepared();
        }
    }

    void Release() noexcept { m_session = nullptr; }

private:
    ReloadSession* m_session = nullptr;
};

} // namespace nova::reload
