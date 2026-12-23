#include "reload_session.hpp"

namespace nova::reload {
namespace {

struct InFlightGuard {
    uint32_t& count;
    explicit InFlightGuard(uint32_t& value) noexcept : count(value) { ++count; }
    ~InFlightGuard() noexcept {
        if (count > 0) {
            --count;
        }
    }
};

} // namespace

ReloadSession::ReloadSession(AllocatorContext allocator) noexcept
    : m_allocator(allocator),
      m_programs(allocator),
      m_instances(allocator),
      m_subscriptions(allocator),
      m_preparedPrograms(allocator),
      m_stagedStates(allocator),
      m_stagedSubscriptions(allocator) {}

ReloadSession::~ReloadSession() = default;

Error ReloadSession::Fail(ReloadDiagnostic* diagnostic, ErrorCode code, ReloadPhase phase, const char* message,
                          ProgramId program, uint64_t fieldId, StringView detail) noexcept {
    if (diagnostic != nullptr) {
        SetDiagnostic(*diagnostic, code, phase, detail.IsEmpty() ? StringView(message) : detail, program, 0, fieldId);
        return diagnostic->error;
    }
    return Error{code, StringView("Reload"),
                 StringView(detail.IsEmpty() ? message : "reload operation failed"), 0};
}

ReloadSession::ProgramRecord* ReloadSession::FindProgram(ProgramId program) noexcept {
    for (size_t i = 0; i < m_programs.Size(); ++i) {
        ProgramRecord& record = m_programs.Data()[i];
        if (record.used && record.id == program) {
            return &record;
        }
    }
    return nullptr;
}
const ReloadSession::ProgramRecord* ReloadSession::FindProgram(ProgramId program) const noexcept {
    for (size_t i = 0; i < m_programs.Size(); ++i) {
        if (m_programs.Data()[i].used && m_programs.Data()[i].id == program) {
            return &m_programs.Data()[i];
        }
    }
    return nullptr;
}
ReloadSession::InstanceRecord* ReloadSession::FindInstance(InstanceHandle instance) noexcept {
    if (instance.index == 0 || instance.index > m_instances.Size()) {
        return nullptr;
    }
    InstanceRecord& record = m_instances.Data()[instance.index - 1];
    return record.used && record.generation == instance.generation ? &record : nullptr;
}
const ReloadSession::InstanceRecord* ReloadSession::FindInstance(InstanceHandle instance) const noexcept {
    if (instance.index == 0 || instance.index > m_instances.Size()) {
        return nullptr;
    }
    const InstanceRecord& record = m_instances.Data()[instance.index - 1];
    return record.used && record.generation == instance.generation ? &record : nullptr;
}
const ReloadSession::PreparedProgram* ReloadSession::FindPrepared(ProgramId program) const noexcept {
    for (size_t i = 0; i < m_preparedPrograms.Size(); ++i) {
        if (m_preparedPrograms.Data()[i].id == program) {
            return &m_preparedPrograms.Data()[i];
        }
    }
    return nullptr;
}

void ReloadSession::ClearPrepared() noexcept {
    m_preparedPrograms.Clear();
    m_stagedStates.Clear();
    m_stagedSubscriptions.Clear();
    m_stagedStats = MigrationStats{};
    m_stagedRevoked = 0;
    m_stagedNextSubscriptionId = m_nextSubscriptionId;
    m_hasPrepared = false;
}

void ReloadSession::ReleaseCall(uint32_t instanceIndex, uint64_t instanceGeneration) noexcept {
    (void)instanceIndex;
    (void)instanceGeneration;
    if (m_inFlight > 0) {
        --m_inFlight;
    }
}

CallLease::~CallLease() { End(); }

CallLease::CallLease(CallLease&& other) noexcept
    : m_owner(other.m_owner), m_instanceIndex(other.m_instanceIndex),
      m_instanceGeneration(other.m_instanceGeneration) {
    other.m_owner = nullptr;
    other.m_instanceIndex = 0;
    other.m_instanceGeneration = 0;
}

CallLease& CallLease::operator=(CallLease&& other) noexcept {
    if (this != &other) {
        End();
        m_owner = other.m_owner;
        m_instanceIndex = other.m_instanceIndex;
        m_instanceGeneration = other.m_instanceGeneration;
        other.m_owner = nullptr;
        other.m_instanceIndex = 0;
        other.m_instanceGeneration = 0;
    }
    return *this;
}

void CallLease::End() noexcept {
    if (m_owner != nullptr) {
        ReloadSession* owner = m_owner;
        const uint32_t index = m_instanceIndex;
        const uint64_t generation = m_instanceGeneration;
        m_owner = nullptr;
        m_instanceIndex = 0;
        m_instanceGeneration = 0;
        owner->ReleaseCall(index, generation);
    }
}

Result<void> ReloadSession::RegisterProgram(Unique<IReloadProgram> program,
                                            ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (!program) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare, "null program registration"));
    }
    const ProgramId id = program->Id();
    if (id == 0) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare, "program id must be non-zero"));
    }
    if (FindProgram(id) != nullptr) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::AlreadyExists, ReloadPhase::Prepare, "duplicate program registration", id));
    }
    {
        ReloadDiagnostic schemaDiag{};
        auto valid = ValidateStateSchema(program->Schema(), diagnostic != nullptr ? diagnostic : &schemaDiag);
        if (!valid) {
            if (diagnostic != nullptr) {
                diagnostic->phase = ReloadPhase::Prepare;
                diagnostic->program = id;
                return Result<void>::Failure(diagnostic->error);
            }
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare, "invalid program schema", id));
        }
    }
    {
        ReloadDiagnostic bindDiag{};
        ReloadDiagnostic& bindRef = diagnostic != nullptr ? *diagnostic : bindDiag;
        ClearDiagnostic(bindRef);
        auto bound = program->Bind(bindRef);
        if (!bound) {
            StringView detail = !bindRef.error.message.IsEmpty() ? bindRef.error.message : bound.GetError().message;
            return Result<void>::Failure(Fail(diagnostic, bound.Code(), ReloadPhase::Binding,
                                              "initial program binding failed", id, 0, detail));
        }
    }
    ProgramRecord record;
    record.used = true;
    record.id = id;
    record.version = 1;
    record.program = std::move(program);
    if (!m_programs.Reserve(m_programs.Size() + 1) || !m_programs.TryPushBack(std::move(record))) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "program table allocation", id));
    }
    return Result<void>::Success();
}

Result<InstanceHandle> ReloadSession::CreateInstance(ProgramId programId,
                                                     ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    const ProgramRecord* program = FindProgram(programId);
    if (program == nullptr) {
        return Result<InstanceHandle>::Failure(
            Fail(diagnostic, ErrorCode::NotFound, ReloadPhase::Instance, "program not registered", programId));
    }
    StateInstance initial(m_allocator);
    auto initialized = initial.InitializeDefaults(program->program->Schema(), diagnostic);
    if (!initialized) {
        if (diagnostic != nullptr) {
            diagnostic->phase = ReloadPhase::Instance;
            diagnostic->program = programId;
            return Result<InstanceHandle>::Failure(diagnostic->error);
        }
        return Result<InstanceHandle>::Failure(
            Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Instance, "instance initialization failed",
                 programId));
    }
    InstanceRecord record(m_allocator);
    record.used = true;
    record.generation = 1;
    record.program = programId;
    record.state = std::move(initial);
    if (!m_instances.Reserve(m_instances.Size() + 1) || !m_instances.TryPushBack(std::move(record))) {
        return Result<InstanceHandle>::Failure(
            Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Instance, "instance table allocation", programId));
    }
    InstanceHandle handle;
    handle.index = static_cast<uint32_t>(m_instances.Size());
    handle.generation = 1;
    return Result<InstanceHandle>::Success(handle);
}

Result<void> ReloadSession::PrepareFromClosure(const DependencyGraph& graph, Span<const ModuleId> changedModules,
                                               const ProgramFactory& factory,
                                               ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (m_hasPrepared) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Prepare, "prepared batch already pending"));
    }
    ReloadDiagnostic localDiag{};
    ReloadDiagnostic& graphDiag = diagnostic != nullptr ? *diagnostic : localDiag;
    auto closure = graph.ComputeChangeClosure(changedModules, &graphDiag);
    if (!closure) {
        if (diagnostic != nullptr) {
            return Result<void>::Failure(diagnostic->error);
        }
        return Result<void>::Failure(
            Fail(nullptr, closure.Code(), ReloadPhase::Graph, "dependency closure failed"));
    }
    return PreparePrograms(closure.Value().programs.AsSpan(), factory, diagnostic);
}

Result<void> ReloadSession::PreparePrograms(Span<const ProgramId> programs, const ProgramFactory& factory,
                                            ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (m_hasPrepared) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Prepare, "prepared batch already pending"));
    }
    if (factory.prepare == nullptr) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare, "program factory missing"));
    }
    if (programs.Size() == 0) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare, "empty program closure"));
    }
    Array<ProgramId> sorted(m_allocator);
    if (!sorted.Reserve(programs.Size())) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "program closure allocation"));
    }
    for (size_t i = 0; i < programs.Size(); ++i) {
        if (!sorted.TryPushBack(programs[i])) {
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "program closure append"));
        }
    }
    for (size_t i = 1; i < sorted.Size(); ++i) {
        const ProgramId value = sorted.Data()[i];
        size_t j = i;
        while (j > 0 && sorted.Data()[j - 1] > value) {
            sorted.Data()[j] = sorted.Data()[j - 1];
            --j;
        }
        sorted.Data()[j] = value;
    }
    for (size_t i = 0; i < sorted.Size(); ++i) {
        const ProgramId programId = sorted.Data()[i];
        if (i > 0 && sorted.Data()[i - 1] == programId) {
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::AlreadyExists, ReloadPhase::Prepare,
                     "duplicate program in closure batch", programId));
        }
        if (FindProgram(programId) == nullptr) {
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::NotFound, ReloadPhase::Prepare, "program not registered", programId));
        }
    }

    ClearPrepared();
    bool succeeded = false;
    auto cleanup = [&]() noexcept {
        if (!succeeded) {
            ClearPrepared();
        }
    };

    for (size_t index = 0; index < sorted.Size(); ++index) {
        const ProgramId programId = sorted.Data()[index];
        ProgramRecord* active = FindProgram(programId);
        if (active == nullptr) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::NotFound, ReloadPhase::Prepare, "program not registered", programId));
        }
        if (active->version == UINT64_MAX) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::Overflow, ReloadPhase::Prepare, "program version exhausted", programId));
        }
        const uint64_t candidateVersion = active->version + 1u;
        ReloadDiagnostic factoryDiag{};
        ReloadDiagnostic& factoryRef = diagnostic != nullptr ? *diagnostic : factoryDiag;
        ClearDiagnostic(factoryRef);
        auto prepared = factory.prepare(factory.context, programId, candidateVersion, factoryRef);
        if (!prepared) {
            StringView detail = !factoryRef.error.message.IsEmpty() ? factoryRef.error.message
                                                                    : prepared.GetError().message;
            cleanup();
            return Result<void>::Failure(Fail(diagnostic, prepared.Code(), ReloadPhase::Prepare,
                                              "program prepare failed", programId, factoryRef.fieldId, detail));
        }
        Unique<IReloadProgram> candidate = std::move(prepared.Value());
        if (!candidate) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Prepare, "factory returned null program",
                     programId));
        }
        if (candidate->Id() != programId) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                     "candidate program identity mismatch", programId));
        }
        {
            ReloadDiagnostic schemaDiag{};
            auto schemaValid = ValidateStateSchema(candidate->Schema(), diagnostic != nullptr ? diagnostic : &schemaDiag);
            if (!schemaValid) {
                cleanup();
                if (diagnostic != nullptr) {
                    diagnostic->phase = ReloadPhase::Prepare;
                    diagnostic->program = programId;
                    return Result<void>::Failure(diagnostic->error);
                }
                return Result<void>::Failure(
                    Fail(diagnostic, schemaValid.Code(), ReloadPhase::Prepare, "candidate schema invalid", programId));
            }
        }
        {
            ReloadDiagnostic bindDiag{};
            ReloadDiagnostic& bindRef = diagnostic != nullptr ? *diagnostic : bindDiag;
            ClearDiagnostic(bindRef);
            auto bound = candidate->Bind(bindRef);
            if (!bound) {
                StringView detail = !bindRef.error.message.IsEmpty() ? bindRef.error.message : bound.GetError().message;
                cleanup();
                return Result<void>::Failure(Fail(diagnostic, bound.Code(), ReloadPhase::Binding,
                                                  "program binding failed", programId, bindRef.fieldId, detail));
            }
        }
        PreparedProgram pending;
        pending.id = programId;
        pending.version = candidateVersion;
        pending.program = std::move(candidate);
        if (!m_preparedPrograms.Reserve(m_preparedPrograms.Size() + 1) ||
            !m_preparedPrograms.TryPushBack(std::move(pending))) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "prepared program table allocation",
                     programId));
        }
    }

    // Schema history belongs to the program. It must survive periods with zero
    // instances, otherwise a tombstone could be dropped and later reused.
    for (size_t i = 0; i < m_preparedPrograms.Size(); ++i) {
        const PreparedProgram& pending = m_preparedPrograms.Data()[i];
        const ProgramId id = pending.id;
        const ProgramRecord* active = FindProgram(id);
        if (active == nullptr) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Migration, "active program missing", id));
        }
        auto valid = ValidateStateEvolution(active->program->Schema(), pending.program->Schema(), diagnostic);
        if (!valid) {
            cleanup();
            if (diagnostic != nullptr) {
                diagnostic->program = id;
            }
            return valid;
        }
    }

    // Stage state migrations against immutable candidates; live state/programs
    // and subscriptions are still completely untouched here.
    m_stagedStats = MigrationStats{};
    if (!m_stagedStates.Reserve(m_instances.Size())) {
        cleanup();
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration, "staged state allocation"));
    }
    for (size_t i = 0; i < m_instances.Size(); ++i) {
        InstanceRecord& instance = m_instances.Data()[i];
        if (!instance.used) {
            continue;
        }
        const PreparedProgram* pending = FindPrepared(instance.program);
        if (pending == nullptr) {
            continue;
        }
        const ProgramRecord* oldProgram = FindProgram(instance.program);
        if (oldProgram == nullptr) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Migration, "active program missing",
                     instance.program));
        }
        StateInstance migrated(m_allocator);
        MigrationStats stats{};
        ReloadDiagnostic migrationDiag{};
        ReloadDiagnostic& migrationRef = diagnostic != nullptr ? *diagnostic : migrationDiag;
        auto migratedResult = MigrateState(m_allocator, oldProgram->program->Schema(), pending->program->Schema(),
                                           instance.state, migrated, stats, &migrationRef);
        if (!migratedResult) {
            cleanup();
            if (diagnostic != nullptr) {
                diagnostic->phase = ReloadPhase::Migration;
                diagnostic->program = instance.program;
                return Result<void>::Failure(diagnostic->error);
            }
            return Result<void>::Failure(
                Fail(diagnostic, migratedResult.Code(), ReloadPhase::Migration, "state migration failed",
                     instance.program));
        }
        m_stagedStats.preservedFields += stats.preservedFields;
        m_stagedStats.addedFields += stats.addedFields;
        m_stagedStats.droppedFields += stats.droppedFields;
        for (uint32_t dropped = 0; dropped < stats.droppedIdCount; ++dropped) {
            if (m_stagedStats.droppedIdCount < m_stagedStats.droppedIds.Size()) {
                m_stagedStats.droppedIds[m_stagedStats.droppedIdCount++] = stats.droppedIds[dropped];
            }
        }
        StagedState staged(m_allocator);
        staged.instanceIndex = static_cast<uint32_t>(i);
        staged.state = std::move(migrated);
        if (!m_stagedStates.Reserve(m_stagedStates.Size() + 1) ||
            !m_stagedStates.TryPushBack(std::move(staged))) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration, "staged state append",
                     instance.program));
        }
    }

    // Stage the rebuilt callback subscription table and verify every target
    // program/method signature before any swap.
    m_stagedSubscriptions.Clear();
    if (!m_stagedSubscriptions.Reserve(m_subscriptions.Size())) {
        cleanup();
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Callback, "callback table allocation"));
    }
    uint64_t nextSubscriptionId = m_nextSubscriptionId;
    uint64_t revoked = 0;
    for (size_t i = 0; i < m_subscriptions.Size(); ++i) {
        const Subscription& oldSubscription = m_subscriptions.Data()[i];
        const InstanceRecord* receiver = nullptr;
        if (oldSubscription.instanceIndex != 0 && oldSubscription.instanceIndex <= m_instances.Size()) {
            const InstanceRecord& candidate = m_instances.Data()[oldSubscription.instanceIndex - 1];
            if (candidate.used && candidate.generation == oldSubscription.instanceGeneration) {
                receiver = &candidate;
            }
        }
        if (receiver == nullptr) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidHandle, ReloadPhase::Callback, "callback receiver missing"));
        }
        const PreparedProgram* pending = FindPrepared(receiver->program);
        const ProgramRecord* active = FindProgram(receiver->program);
        IReloadProgram* target = nullptr;
        uint64_t targetVersion = 0;
        if (pending != nullptr) {
            target = pending->program.Get();
            targetVersion = pending->version;
        } else if (active != nullptr) {
            target = active->program.Get();
            targetVersion = active->version;
        }
        if (target == nullptr || !target->SupportsMethod(oldSubscription.method)) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Callback,
                     "callback method signature missing in candidate", receiver->program));
        }
        Subscription rebuilt = oldSubscription;
        rebuilt.id = nextSubscriptionId++;
        rebuilt.programVersion = targetVersion;
        if (!m_stagedSubscriptions.TryPushBack(rebuilt)) {
            cleanup();
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Callback, "callback table append"));
        }
        ++revoked;
    }
    m_stagedRevoked = revoked;
    m_stagedNextSubscriptionId = nextSubscriptionId;
    m_hasPrepared = true;
    succeeded = true;
    return Result<void>::Success();
}

Result<void> ReloadSession::CommitPrepared(uint64_t nextTick, ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (!m_hasPrepared) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::NotFound, ReloadPhase::Commit, "no prepared batch to commit"));
    }
    if (m_inTick) {
        ++m_failedCommits;
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Drain,
                 "commit requires tick boundary (tick in progress)"));
    }
    if (m_inFlight != 0) {
        ++m_failedCommits;
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Drain,
                 "in-flight script calls must drain before commit"));
    }
    if (nextTick != m_tick + 1u) {
        ++m_failedCommits;
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Commit,
                 "commit tick must be the next tick boundary"));
    }
    for (size_t i = 0; i < m_preparedPrograms.Size(); ++i) {
        if (FindProgram(m_preparedPrograms.Data()[i].id) == nullptr) {
            ++m_failedCommits;
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Commit, "prepared program target missing",
                     m_preparedPrograms.Data()[i].id));
        }
    }
    for (size_t i = 0; i < m_stagedStates.Size(); ++i) {
        const StagedState& staged = m_stagedStates.Data()[i];
        if (staged.instanceIndex >= m_instances.Size() || !m_instances.Data()[staged.instanceIndex].used) {
            ++m_failedCommits;
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Commit, "staged instance target missing"));
        }
    }
    for (size_t i = 0; i < m_stagedSubscriptions.Size(); ++i) {
        const Subscription& sub = m_stagedSubscriptions.Data()[i];
        if (sub.instanceIndex == 0 || sub.instanceIndex > m_instances.Size() ||
            !m_instances.Data()[sub.instanceIndex - 1].used ||
            m_instances.Data()[sub.instanceIndex - 1].generation != sub.instanceGeneration) {
            ++m_failedCommits;
            return Result<void>::Failure(
                Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Commit, "staged callback target missing"));
        }
    }
    // No allocation and no failure path past this point: atomic publish.
    for (size_t i = 0; i < m_preparedPrograms.Size(); ++i) {
        PreparedProgram& pending = m_preparedPrograms.Data()[i];
        ProgramRecord* active = FindProgram(pending.id);
        active->program = std::move(pending.program);
        active->version = pending.version;
    }
    for (size_t i = 0; i < m_stagedStates.Size(); ++i) {
        StagedState& staged = m_stagedStates.Data()[i];
        m_instances.Data()[staged.instanceIndex].state = std::move(staged.state);
    }
    m_subscriptions = std::move(m_stagedSubscriptions);
    m_nextSubscriptionId = m_stagedNextSubscriptionId;
    m_revokedCallbacks += m_stagedRevoked;
    m_lastMigrationStats = m_stagedStats;
    m_tick = nextTick;
    m_preparedPrograms.Clear();
    m_stagedStates.Clear();
    m_stagedSubscriptions.Clear();
    m_stagedStats = MigrationStats{};
    m_stagedRevoked = 0;
    m_stagedNextSubscriptionId = m_nextSubscriptionId;
    m_hasPrepared = false;
    return Result<void>::Success();
}

void ReloadSession::CancelPrepared() noexcept {
    if (!m_hasPrepared) {
        return;
    }
    ClearPrepared();
    ++m_canceledBatches;
}

Result<int32_t> ReloadSession::Call(InstanceHandle instanceHandle, const MethodSignature& method, int32_t argument,
                                    ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    InstanceRecord* instance = FindInstance(instanceHandle);
    if (instance == nullptr) {
        return Result<int32_t>::Failure(
            Fail(diagnostic, ErrorCode::InvalidHandle, ReloadPhase::Call, "invalid instance handle"));
    }
    const ProgramRecord* program = FindProgram(instance->program);
    if (program == nullptr || !program->program) {
        return Result<int32_t>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Call, "active program missing",
                 instance->program));
    }
    if (method.method == 0 || !program->program->SupportsMethod(method)) {
        return Result<int32_t>::Failure(
            Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Call,
                 "method signature not supported by active program", instance->program));
    }
    StateInstance draft(m_allocator);
    ReloadDiagnostic cloneDiag{};
    ReloadDiagnostic& cloneRef = diagnostic != nullptr ? *diagnostic : cloneDiag;
    auto cloned = draft.CloneFrom(instance->state, &cloneRef);
    if (!cloned) {
        if (diagnostic != nullptr) {
            diagnostic->phase = ReloadPhase::Call;
            diagnostic->program = instance->program;
            return Result<int32_t>::Failure(diagnostic->error);
        }
        return Result<int32_t>::Failure(Fail(diagnostic, cloned.Code(), ReloadPhase::Call, "state clone failed",
                                            instance->program));
    }
    InFlightGuard inflight(m_inFlight);
    ReloadDiagnostic invokeDiag{};
    ReloadDiagnostic& invokeRef = diagnostic != nullptr ? *diagnostic : invokeDiag;
    auto invoked = program->program->Invoke(draft, method, argument, invokeRef);
    if (!invoked) {
        if (diagnostic != nullptr) {
            if (diagnostic->error.IsOk()) {
                const StringView detail = invoked.GetError().message;
                return Result<int32_t>::Failure(Fail(diagnostic, invoked.Code(), ReloadPhase::Call,
                                                     "script invocation failed", instance->program, 0, detail));
            }
            diagnostic->phase = ReloadPhase::Call;
            diagnostic->program = instance->program;
            return Result<int32_t>::Failure(diagnostic->error);
        }
        return Result<int32_t>::Failure(
            Fail(diagnostic, invoked.Code(), ReloadPhase::Call, "script invocation failed", instance->program));
    }
    instance->state = std::move(draft);
    return invoked;
}

Result<void> ReloadSession::BeginCall(InstanceHandle instanceHandle, CallLease& lease,
                                      ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (lease.Active()) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Drain, "call lease already active"));
    }
    if (FindInstance(instanceHandle) == nullptr) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidHandle, ReloadPhase::Drain, "invalid instance handle for call lease"));
    }
    ++m_inFlight;
    lease.m_owner = this;
    lease.m_instanceIndex = instanceHandle.index;
    lease.m_instanceGeneration = instanceHandle.generation;
    return Result<void>::Success();
}

Result<uint64_t> ReloadSession::ConnectCallback(EventId event, InstanceHandle receiver,
                                                const MethodSignature& method,
                                                ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (event == 0 || method.method == 0) {
        return Result<uint64_t>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Callback, "invalid callback identity"));
    }
    const InstanceRecord* instance = FindInstance(receiver);
    if (instance == nullptr) {
        return Result<uint64_t>::Failure(
            Fail(diagnostic, ErrorCode::InvalidHandle, ReloadPhase::Callback, "callback receiver instance missing"));
    }
    const ProgramRecord* program = FindProgram(instance->program);
    if (program == nullptr || !program->program) {
        return Result<uint64_t>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Callback, "callback active program missing",
                 instance->program));
    }
    if (!program->program->SupportsMethod(method)) {
        return Result<uint64_t>::Failure(
            Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Callback,
                 "callback method not supported by receiver program", instance->program));
    }
    for (size_t i = 0; i < m_subscriptions.Size(); ++i) {
        const Subscription& existing = m_subscriptions.Data()[i];
        if (existing.event == event && existing.instanceIndex == receiver.index &&
            existing.instanceGeneration == receiver.generation && existing.method == method) {
            return Result<uint64_t>::Failure(
                Fail(diagnostic, ErrorCode::AlreadyExists, ReloadPhase::Callback,
                     "duplicate callback subscription", instance->program));
        }
    }
    const uint64_t id = m_nextSubscriptionId;
    Subscription subscription;
    subscription.id = id;
    subscription.event = event;
    subscription.instanceIndex = receiver.index;
    subscription.instanceGeneration = receiver.generation;
    subscription.method = method;
    subscription.programVersion = program->version;
    if (!m_subscriptions.Reserve(m_subscriptions.Size() + 1) ||
        !m_subscriptions.TryPushBack(subscription)) {
        return Result<uint64_t>::Failure(
            Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Callback, "callback table allocation",
                 instance->program));
    }
    ++m_nextSubscriptionId;
    return Result<uint64_t>::Success(id);
}

Result<uint32_t> ReloadSession::DispatchCallback(EventId event, int32_t argument,
                                                 ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (event == 0) {
        return Result<uint32_t>::Failure(
            Fail(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Callback, "zero callback event id"));
    }
    InFlightGuard inflight(m_inFlight);
    uint32_t delivered = 0;
    for (size_t i = 0; i < m_subscriptions.Size(); ++i) {
        const Subscription& subscription = m_subscriptions.Data()[i];
        if (subscription.event != event) {
            continue;
        }
        InstanceRecord* instance = nullptr;
        if (subscription.instanceIndex != 0 && subscription.instanceIndex <= m_instances.Size()) {
            InstanceRecord& candidate = m_instances.Data()[subscription.instanceIndex - 1];
            if (candidate.used && candidate.generation == subscription.instanceGeneration) {
                instance = &candidate;
            }
        }
        if (instance == nullptr) {
            return Result<uint32_t>::Failure(
                Fail(diagnostic, ErrorCode::InvalidHandle, ReloadPhase::Callback, "callback receiver stale"));
        }
        const ProgramRecord* program = FindProgram(instance->program);
        if (program == nullptr || !program->program || !program->program->SupportsMethod(subscription.method)) {
            return Result<uint32_t>::Failure(
                Fail(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Callback,
                     "callback method unavailable", instance->program));
        }
        StateInstance draft(m_allocator);
        ReloadDiagnostic cloneDiag{};
        auto cloned = draft.CloneFrom(instance->state, &cloneDiag);
        if (!cloned) {
            return Result<uint32_t>::Failure(
                Fail(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Callback, "callback state clone failed",
                     instance->program));
        }
        ReloadDiagnostic invokeDiag{};
        auto invoked = program->program->Invoke(draft, subscription.method, argument, invokeDiag);
        if (!invoked) {
            if (diagnostic != nullptr) {
                const StringView detail = !invokeDiag.error.message.IsEmpty() ? invokeDiag.error.message
                                                                              : StringView("callback invocation failed");
                SetDiagnostic(*diagnostic, invoked.Code(), ReloadPhase::Callback, detail, instance->program,
                              invokeDiag.module, invokeDiag.fieldId, StringView(invokeDiag.file), invokeDiag.line);
                return Result<uint32_t>::Failure(diagnostic->error);
            }
            return Result<uint32_t>::Failure(
                Fail(nullptr, invoked.Code(), ReloadPhase::Callback, "callback invocation failed",
                     instance->program, invokeDiag.fieldId, invokeDiag.error.message));
        }
        instance->state = std::move(draft);
        ++delivered;
    }
    return Result<uint32_t>::Success(delivered);
}

Result<void> ReloadSession::BeginTick(ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (m_inTick) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Drain, "tick already active"));
    }
    m_inTick = true;
    return Result<void>::Success();
}

Result<void> ReloadSession::EndTick(ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (!m_inTick) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Drain, "no active tick to end"));
    }
    if (m_inFlight != 0) {
        return Result<void>::Failure(
            Fail(diagnostic, ErrorCode::InvalidState, ReloadPhase::Drain,
                 "active script calls must drain before ending tick"));
    }
    m_inTick = false;
    ++m_tick;
    return Result<void>::Success();
}

const StateInstance* ReloadSession::InstanceState(InstanceHandle instance) const noexcept {
    const InstanceRecord* record = FindInstance(instance);
    return record != nullptr ? &record->state : nullptr;
}

const StateSchema* ReloadSession::ActiveSchema(ProgramId program) const noexcept {
    const ProgramRecord* record = FindProgram(program);
    return record != nullptr && record->program ? &record->program->Schema() : nullptr;
}

uint64_t ReloadSession::ProgramVersion(ProgramId program) const noexcept {
    const ProgramRecord* record = FindProgram(program);
    return record != nullptr ? record->version : 0;
}

uint32_t ReloadSession::ActiveProgramCount() const noexcept {
    uint32_t count = 0;
    for (size_t i = 0; i < m_programs.Size(); ++i) {
        if (m_programs.Data()[i].used) {
            ++count;
        }
    }
    return count;
}

uint32_t ReloadSession::PreparedProgramCount() const noexcept {
    return m_hasPrepared ? static_cast<uint32_t>(m_preparedPrograms.Size()) : 0;
}

uint32_t ReloadSession::ActiveCallbackCount() const noexcept {
    return static_cast<uint32_t>(m_subscriptions.Size());
}

bool ReloadSession::IsCallbackActive(uint64_t subscriptionId) const noexcept {
    if (subscriptionId == 0) {
        return false;
    }
    for (size_t i = 0; i < m_subscriptions.Size(); ++i) {
        if (m_subscriptions.Data()[i].id == subscriptionId) {
            return true;
        }
    }
    return false;
}

uint64_t ReloadSession::ActiveCallbackId(EventId event, InstanceHandle receiver, MethodId method) const noexcept {
    if (event == 0 || method == 0 || !FindInstance(receiver)) {
        return 0;
    }
    for (size_t i = 0; i < m_subscriptions.Size(); ++i) {
        const Subscription& subscription = m_subscriptions.Data()[i];
        if (subscription.event == event && subscription.instanceIndex == receiver.index &&
            subscription.instanceGeneration == receiver.generation && subscription.method.method == method) {
            return subscription.id;
        }
    }
    return 0;
}

} // namespace nova::reload
