#include "scripting.hpp"

namespace nova::script {
namespace {
struct BusyGuard {
    explicit BusyGuard(bool& flag) : busy(flag) { busy = true; }
    ~BusyGuard() { busy = false; }
    bool& busy;
};

constexpr bool IsValidKind(Kind kind) noexcept {
    return kind == Kind::Int32 || kind == Kind::Opaque;
}

constexpr bool IsValidMigration(Migration migration) noexcept {
    return migration == Migration::LogicOnly || migration == Migration::AddDefaults;
}

bool SameStateLayout(const ScriptStateBlock& left, const ScriptStateBlock& right) noexcept {
    if (left.typeGuid != right.typeGuid || left.count != right.count || left.count > kFields) {
        return false;
    }
    for (unsigned i = 0; i < left.count; ++i) {
        if (left.fields[i].id != right.fields[i].id || left.fields[i].kind != right.fields[i].kind ||
            left.fields[i].usage != right.fields[i].usage) {
            return false;
        }
    }
    return true;
}

void LatchDiagnosticError(ScriptDiagnostic& diagnostic, const Error& error) noexcept {
    if (diagnostic.error.IsOk()) {
        diagnostic.error = error;
    }
}
} // namespace

int ScriptStateBlock::Index(uint32_t id) const noexcept {
    if (!id) {
        return -1;
    }
    for (unsigned i = 0; i < count && i < kFields; ++i) {
        if (fields[i].id == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

Result<void> ScriptStateBlock::Validate() const noexcept {
    if (!typeGuid || count > kFields) {
        return Fail(ErrorCode::InvalidArgument, "invalid state layout");
    }
    for (unsigned i = 0; i < count; ++i) {
        const Field& field = fields[i];
        if (!field.id || Index(field.id) != static_cast<int>(i) || (field.usage & ~(Save | Observe)) ||
            !IsValidKind(field.kind)) {
            return Fail(ErrorCode::InvalidArgument, "invalid field declaration", field.id);
        }
    }
    return {};
}

Result<void> Capture(const ScriptStateBlock& state, ScriptSnapshot& output) noexcept {
    const auto valid = state.Validate();
    if (!valid) {
        return valid;
    }
    ScriptSnapshot draft{state.typeGuid};
    for (unsigned i = 0; i < state.count; ++i) {
        const Field& field = state.fields[i];
        if (!field.usage) {
            continue;
        }
        if (field.kind != Kind::Int32) {
            return Fail(ErrorCode::IncompatibleContent, "non-serializable field", field.id);
        }
        unsigned at = draft.count++;
        while (at && draft.entries[at - 1].id > field.id) {
            draft.entries[at] = draft.entries[at - 1];
            --at;
        }
        draft.entries[at] = {field.id, field.value};
    }
    output = draft;
    return {};
}

Result<void> Restore(const ScriptSnapshot& input, ScriptStateBlock& state) noexcept {
    const auto valid = state.Validate();
    if (!valid) {
        return valid;
    }
    if (input.typeGuid != state.typeGuid || input.count > kFields) {
        return Fail(ErrorCode::IncompatibleContent, "wrong snapshot schema");
    }
    ScriptStateBlock draft = state;
    uint32_t previous = 0;
    for (unsigned i = 0; i < input.count; ++i) {
        const auto& entry = input.entries[i];
        const int index = draft.Index(entry.id);
        if (entry.id <= previous || index < 0 || draft.fields[index].kind != Kind::Int32 ||
            !draft.fields[index].usage) {
            return Fail(ErrorCode::IncompatibleContent, "incompatible snapshot field", entry.id);
        }
        previous = entry.id;
        draft.fields[index].value = entry.value;
    }
    state = draft;
    return {};
}

SceneWorld* HostState::Resolve() const noexcept {
    SceneWorld* world = worlds.Find(owner.world);
    return world && world->Entities().IsAlive(owner.local) && !world->Entities().Pending(owner.local) ? world : nullptr;
}

IScriptLanguage* ScriptServer::Find(uint32_t id) const noexcept {
    if (!id) {
        return nullptr;
    }
    for (IScriptLanguage* language : m_languages) {
        if (language && language->Id() == id) {
            return language;
        }
    }
    return nullptr;
}
Result<void> ScriptServer::Register(IScriptLanguage& language) noexcept {
    if (!language.Id() || language.Name().IsEmpty() || language.Name().ContainsEmbeddedNul()) {
        return Fail(ErrorCode::InvalidArgument, "language identity");
    }
    size_t emptyIndex = 8;
    for (size_t i = 0; i < 8; ++i) {
        if (!m_languages[i]) {
            if (emptyIndex == 8) {
                emptyIndex = i;
            }
        } else if (m_languages[i]->Id() == language.Id() || m_languages[i]->Name() == language.Name()) {
            return Fail(ErrorCode::AlreadyExists, "duplicate language");
        }
    }
    if (emptyIndex == 8) {
        return Fail(ErrorCode::OutOfCapacity, "language registry full");
    }
    m_languages[emptyIndex] = &language;
    m_activeContexts[emptyIndex] = 0;
    return {};
}
Result<void> ScriptServer::Unregister(uint32_t id) noexcept {
    if (!id) {
        return Fail(ErrorCode::NotFound, "language");
    }
    for (size_t i = 0; i < 8; ++i) {
        if (m_languages[i] && m_languages[i]->Id() == id) {
            if (m_activeContexts[i] != 0) {
                return Fail(ErrorCode::InvalidState, "language active");
            }
            m_languages[i] = nullptr;
            return {};
        }
    }
    return Fail(ErrorCode::NotFound, "language");
}
bool ScriptServer::AcquireLanguage(uint32_t id) noexcept {
    if (!id) {
        return false;
    }
    for (size_t i = 0; i < 8; ++i) {
        if (m_languages[i] && m_languages[i]->Id() == id) {
            if (m_activeContexts[i] == UINT32_MAX) {
                return false;
            }
            ++m_activeContexts[i];
            return true;
        }
    }
    return false;
}
void ScriptServer::ReleaseLanguage(uint32_t id) noexcept {
    if (!id) {
        return;
    }
    for (size_t i = 0; i < 8; ++i) {
        if (m_languages[i] && m_languages[i]->Id() == id && m_activeContexts[i] != 0) {
            --m_activeContexts[i];
            return;
        }
    }
}

ScriptGroup::~ScriptGroup() {
    if (m_context) {
        const uint32_t languageId = m_context->program.language;
        delete m_context;
        m_context = nullptr;
        m_server.ReleaseLanguage(languageId);
    }
}

Result<void> ScriptGroup::Load(const ScriptAsset& asset, ScriptDiagnostic& diagnostic, Migration migration,
                               FinalBinding validate) noexcept {
    if (m_busy) {
        const Error err = Fail(ErrorCode::InvalidState, "world or transaction unavailable");
        LatchDiagnosticError(diagnostic, err);
        return err;
    }
    diagnostic = {};
    const SceneWorld* world = m_worlds.Find(m_world);
    if (!world) {
        diagnostic.error = Fail(ErrorCode::InvalidState, "world or transaction unavailable");
        return diagnostic.error;
    }
    BusyGuard guard(m_busy);
    if (!IsValidMigration(migration)) {
        diagnostic.error = Fail(ErrorCode::InvalidArgument, "invalid migration mode");
        return diagnostic.error;
    }
    IScriptLanguage* language = m_server.Find(asset.language);
    if (!language || !asset.guid) {
        diagnostic.error = Fail(ErrorCode::InvalidArgument, "unknown language or invalid asset");
        return diagnostic.error;
    }
    const Result<void> layoutValid = asset.defaults.Validate();
    if (!layoutValid) {
        diagnostic.error = layoutValid.GetError();
        return diagnostic.error;
    }
    uint64_t version = 1;
    if (m_context) {
        const auto& old = m_context->program;
        if (!language->SupportsMigration() || old.guid != asset.guid || old.language != asset.language ||
            old.defaults.typeGuid != asset.defaults.typeGuid || old.version == UINT64_MAX ||
            (migration == Migration::LogicOnly && old.defaults.count != asset.defaults.count)) {
            diagnostic.error = Fail(ErrorCode::VersionMismatch, "incompatible program change");
            return diagnostic.error;
        }
        for (unsigned i = 0; i < old.defaults.count; ++i) {
            const Field& field = old.defaults.fields[i];
            const int next = asset.defaults.Index(field.id);
            if (next < 0 || asset.defaults.fields[next].kind != field.kind ||
                asset.defaults.fields[next].usage != field.usage) {
                diagnostic.error = Fail(ErrorCode::IncompatibleContent, "incompatible field", field.id);
                return diagnostic.error;
            }
        }
        version = old.version + 1;
    }
    // Never move a live instance. Reserve both tables before publishing the first program.
    const AllocatorContext allocator = world->Allocator();
    const uint32_t capacity = world->Entities().Capacity();
    Array<Instance> instances(allocator);
    Array<Signal> signals(allocator);
    Array<ScriptStateBlock> staged(allocator);
    if ((!m_context && (!instances.Reserve(capacity) || !signals.Reserve(capacity))) ||
        !staged.Reserve(m_instances.Size())) {
        diagnostic.error = Fail(ErrorCode::OutOfMemory, "script binding storage");
        return diagnostic.error;
    }
    bool acquiredLanguage = false;
    if (!m_context) {
        if (!m_server.AcquireLanguage(asset.language)) {
            diagnostic.error = Fail(ErrorCode::OutOfCapacity, "language active contexts");
            return diagnostic.error;
        }
        acquiredLanguage = true;
    }
    auto releaseIfNeeded = [&]() noexcept {
        if (acquiredLanguage) {
            m_server.ReleaseLanguage(asset.language);
            acquiredLanguage = false;
        }
    };
    auto prepared = language->Prepare(asset, version, m_world, diagnostic);
    if (!prepared) {
        releaseIfNeeded();
        LatchDiagnosticError(diagnostic, prepared.GetError());
        return prepared.GetError();
    }
    ScriptContext* next = prepared.Value();
    if (!next || next->world != m_world || next->program.version != version ||
        next->program.guid != asset.guid || next->program.language != asset.language ||
        !next->program.defaults.Validate() || !SameStateLayout(next->program.defaults, asset.defaults) ||
        !next->program.entry.method || !IsValidKind(next->program.entry.argument) ||
        !IsValidKind(next->program.entry.result)) {
        delete next;
        releaseIfNeeded();
        diagnostic.error = Fail(ErrorCode::InvalidState, "context identity");
        return diagnostic.error;
    }
    for (size_t i = 0; i < m_instances.Size(); ++i) {
        const Instance& instance = m_instances.Data()[i];
        if (!instance.group) {
            continue;
        }
        if (!HostState{m_worlds, instance.owner}.Resolve()) {
            delete next;
            releaseIfNeeded();
            diagnostic.error = Fail(ErrorCode::InvalidHandle, "expired binding");
            return diagnostic.error;
        }
        ScriptSnapshot image;
        ScriptStateBlock draft = next->program.defaults;
        Result<void> result = Capture(instance.state, image);
        if (result) {
            result = Restore(image, draft);
        }
        if (result && validate) {
            result = validate(next->program, instance.owner, draft);
        }
        if (!result || !HostState{m_worlds, instance.owner}.Resolve()) {
            delete next;
            releaseIfNeeded();
            diagnostic.error = result ? Fail(ErrorCode::InvalidHandle, "expired binding") : result.GetError();
            return diagnostic.error;
        }
        if (!staged.TryPushBack(draft)) {
            delete next;
            releaseIfNeeded();
            diagnostic.error = Fail(ErrorCode::OutOfCapacity, "migration draft");
            return diagnostic.error;
        }
    }
    for (size_t i = 0; i < m_signals.Size(); ++i) {
        const Signal& connection = m_signals.Data()[i];
        if (!connection.id) {
            continue;
        }
        const bool live = Resolve(connection.receiver) && HostState{m_worlds, connection.sender}.Resolve() &&
                          HostState{m_worlds, m_instances.Data()[connection.receiver.index].owner}.Resolve();
        if (live && connection.signature != next->program.entry) {
            delete next;
            releaseIfNeeded();
            diagnostic.error = Fail(ErrorCode::IncompatibleContent, "signal binding");
            return diagnostic.error;
        }
    }
    ScriptContext* previous = m_context;
    if (!previous) {
        m_instances = std::move(instances);
        m_signals = std::move(signals);
    }
    m_context = next;
    acquiredLanguage = false;
    size_t cursor = 0;
    for (size_t i = 0; i < m_instances.Size(); ++i) {
        Instance& instance = m_instances.Data()[i];
        if (instance.group) {
            instance.state = staged.Data()[cursor++];
        }
    }
    Prune();
    delete previous;
    return {};
}

Result<Slot> ScriptGroup::Attach(EntityRef owner) noexcept {
    if (m_busy || !m_context) {
        return Fail(ErrorCode::InvalidState, "no available program");
    }
    if (owner.world != m_world || !HostState{m_worlds, owner}.Resolve()) {
        return Fail(ErrorCode::InvalidHandle, "owner");
    }
    while (m_firstFree < m_instances.Size()) {
        const Instance& slot = m_instances.Data()[m_firstFree];
        if (!slot.group && slot.generation != UINT64_MAX) {
            break;
        }
        ++m_firstFree;
    }
    if (m_firstFree == m_instances.Size() && !m_instances.TryEmplaceBack()) {
        return Fail(ErrorCode::OutOfCapacity, "instance slots");
    }
    const unsigned index = m_firstFree++;
    Instance& instance = m_instances.Data()[index];
    instance.owner = owner;
    instance.group = this;
    instance.state = m_context->program.defaults;
    return Slot{index, ++instance.generation};
}
IScriptInstance* ScriptGroup::Resolve(Slot slot) noexcept {
    if (!slot.generation || slot.index >= m_instances.Size()) {
        return nullptr;
    }
    Instance& instance = m_instances.Data()[slot.index];
    return instance.group && instance.generation == slot.generation ? &instance : nullptr;
}
Result<void> ScriptGroup::Detach(Slot slot) noexcept {
    if (m_busy) {
        return Fail(ErrorCode::InvalidState, "script group busy");
    }
    if (!Resolve(slot)) {
        return Fail(ErrorCode::InvalidHandle, "instance slot");
    }
    Instance& instance = m_instances.Data()[slot.index];
    instance.group = nullptr;
    instance.owner = {};
    instance.state = {};
    if (slot.index < m_firstFree) {
        m_firstFree = slot.index;
    }
    Prune();
    return {};
}
Result<int32_t> ScriptGroup::Instance::Call(int32_t argument, ScriptDiagnostic& diagnostic) noexcept {
    if (!group || !group->m_context || group->m_busy) {
        const Error err = Fail(ErrorCode::InvalidState, "instance unavailable");
        LatchDiagnosticError(diagnostic, err);
        return err;
    }
    diagnostic = {};
    HostState host{group->m_worlds, owner};
    if (!host.Resolve()) {
        diagnostic.error = Fail(ErrorCode::InvalidHandle, "expired owner");
        return diagnostic.error;
    }
    BusyGuard guard(group->m_busy);
    ScriptStateBlock draft = state;
    auto result = group->m_context->Invoke(host, draft, argument, diagnostic);
    if (!result) {
        LatchDiagnosticError(diagnostic, result.GetError());
        return result;
    }
    if (!host.Resolve()) {
        diagnostic.error = Fail(ErrorCode::InvalidHandle, "expired owner after execution");
        return diagnostic.error;
    }
    if (!SameStateLayout(state, draft)) {
        diagnostic.error = Fail(ErrorCode::InvalidState, "corrupted script state layout");
        return diagnostic.error;
    }
    state = draft;
    return result;
}
void ScriptGroup::Prune() noexcept {
    for (size_t i = 0; i < m_signals.Size(); ++i) {
        Signal& connection = m_signals.Data()[i];
        if (connection.id && (!Resolve(connection.receiver) || !HostState{m_worlds, connection.sender}.Resolve() ||
            !HostState{m_worlds, m_instances.Data()[connection.receiver.index].owner}.Resolve())) {
            connection = {};
        }
    }
}
unsigned ScriptGroup::ConnectionCount() noexcept {
    if (!m_busy) {
        Prune();
    }
    unsigned count = 0;
    for (size_t i = 0; i < m_signals.Size(); ++i) {
        const Signal& connection = m_signals.Data()[i];
        if (connection.id && Resolve(connection.receiver) && HostState{m_worlds, connection.sender}.Resolve() &&
            HostState{m_worlds, m_instances.Data()[connection.receiver.index].owner}.Resolve()) {
            ++count;
        }
    }
    return count;
}
Result<void> ScriptGroup::Connect(EntityRef sender, uint32_t signal, Slot receiver, Signature signature) noexcept {
    if (m_busy || !m_context) {
        return Fail(ErrorCode::InvalidState, "script group unavailable");
    }
    if (!Resolve(receiver) || sender.world != m_world || !HostState{m_worlds, sender}.Resolve() ||
        !HostState{m_worlds, m_instances.Data()[receiver.index].owner}.Resolve()) {
        return Fail(ErrorCode::InvalidHandle, "signal endpoint");
    }
    if (!signal || signature != m_context->program.entry) {
        return Fail(ErrorCode::InvalidArgument, "signal signature");
    }
    Prune();
    Signal* freeSlot = nullptr;
    for (size_t i = 0; i < m_signals.Size(); ++i) {
        Signal& item = m_signals.Data()[i];
        if (!item.id && !freeSlot) {
            freeSlot = &item;
        }
        if (item.sender == sender && item.id == signal && item.receiver == receiver) {
            return Fail(ErrorCode::AlreadyExists, "duplicate connection");
        }
    }
    if (!freeSlot) {
        if (!m_signals.TryPushBack(Signal{sender, signal, receiver, signature})) {
            return Fail(ErrorCode::OutOfCapacity, "signal slots");
        }
        return {};
    }
    *freeSlot = {sender, signal, receiver, signature};
    return {};
}
Result<unsigned> ScriptGroup::Emit(EntityRef sender, uint32_t signal, Kind kind, int32_t argument,
                                   ScriptDiagnostic& diagnostic) noexcept {
    if (m_busy) {
        const Error err = Fail(ErrorCode::InvalidState, "script group busy");
        LatchDiagnosticError(diagnostic, err);
        return err;
    }
    diagnostic = {};
    if (!m_context) {
        diagnostic.error = Fail(ErrorCode::InvalidState, "no available program");
        return diagnostic.error;
    }
    if (!IsValidKind(kind)) {
        diagnostic.error = Fail(ErrorCode::InvalidArgument, "signal payload kind");
        return diagnostic.error;
    }
    Prune();
    if (!signal || sender.world != m_world || !HostState{m_worlds, sender}.Resolve()) {
        diagnostic.error = Fail(ErrorCode::InvalidHandle, "signal sender");
        return diagnostic.error;
    }
    unsigned count = 0;
    for (size_t i = 0; i < m_signals.Size(); ++i) {
        const Signal& item = m_signals.Data()[i];
        if (item.id == signal && item.sender == sender) {
            if (kind != item.signature.argument) {
                diagnostic.error = Fail(ErrorCode::InvalidArgument, "signal payload");
                return diagnostic.error;
            }
            IScriptInstance* target = Resolve(item.receiver);
            if (!target) {
                continue;
            }
            auto result = target->Call(argument, diagnostic);
            if (!result) {
                LatchDiagnosticError(diagnostic, result.GetError());
                return result.GetError();
            }
            ++count;
        }
    }
    return count;
}
} // namespace nova::script
