#pragma once
#include <sequence/array.hpp>
#include <world/world.hpp>

namespace nova::script {
inline constexpr unsigned kFields = 16;
inline constexpr uint32_t kHit = 1;
enum class Kind : uint8_t { Int32, Opaque };
enum Usage : uint8_t { Observe = 1, Save = 2 };
struct Field {
    uint32_t id = 0;
    int32_t value = 0;
    uint8_t usage = 0;
    Kind kind = Kind::Int32;
};
struct ScriptStateBlock {
    uint64_t typeGuid = 0;
    unsigned count = 0;
    Field fields[kFields]{};
    [[nodiscard]] Result<void> Validate() const noexcept;
    [[nodiscard]] int Index(uint32_t id) const noexcept;
};
struct ScriptSnapshot {
    uint64_t typeGuid = 0;
    unsigned count = 0;
    struct Entry {
        uint32_t id = 0;
        int32_t value = 0;
        bool operator==(const Entry&) const = default;
    } entries[kFields]{};
    bool operator==(const ScriptSnapshot&) const = default;
};
[[nodiscard]] Result<void> Capture(const ScriptStateBlock& state, ScriptSnapshot& output) noexcept;
[[nodiscard]] Result<void> Restore(const ScriptSnapshot& input, ScriptStateBlock& state) noexcept;

struct ScriptDiagnostic {
    Error error{};
    uint32_t column = 0;
    char file[128]{};
    char detail[384]{};
};
inline Error Fail(ErrorCode code, StringView message, uint32_t position = 0) noexcept {
    return {code, "Script", message, position};
}
// Inputs are borrowed only during preparation. Layout is the asset's authored field manifest.
struct ScriptAsset {
    uint64_t guid;
    uint32_t language;
    StringView path;
    StringView source;
    ScriptStateBlock defaults;
};
struct Signature {
    uint32_t method = kHit;
    Kind argument = Kind::Int32;
    Kind result = Kind::Int32;
    bool operator==(const Signature&) const = default;
};
struct ScriptProgram {
    uint64_t guid;
    uint64_t version;
    uint32_t language;
    ScriptStateBlock defaults;
    Signature entry{};
};
struct HostState {
    WorldManager& worlds;
    EntityRef owner;
    [[nodiscard]] SceneWorld* Resolve() const noexcept;
};
class ScriptContext {
public:
    ScriptContext(const ScriptAsset& asset, uint64_t version, WorldKey key)
        : program{asset.guid, version, asset.language, asset.defaults}, world(key) {}
    virtual ~ScriptContext() = default;
    ScriptContext(const ScriptContext&) = delete;
    ScriptContext& operator=(const ScriptContext&) = delete;
    const ScriptProgram program;
    const WorldKey world;
    [[nodiscard]] virtual Result<int32_t> Invoke(HostState host, ScriptStateBlock& candidate, int32_t argument,
                                                 ScriptDiagnostic& diagnostic) noexcept = 0;
};
class IScriptLanguage {
public:
    virtual ~IScriptLanguage() = default;
    [[nodiscard]] virtual uint32_t Id() const noexcept = 0;
    [[nodiscard]] virtual StringView Name() const noexcept = 0;
    [[nodiscard]] virtual bool SupportsMigration() const noexcept = 0;
    // On success ownership transfers to the caller. Destroy before unloading the language.
    [[nodiscard]] virtual Result<ScriptContext*> Prepare(const ScriptAsset&, uint64_t version, WorldKey,
                                                        ScriptDiagnostic&) noexcept = 0;
};
class ScriptServer {
public:
    [[nodiscard]] Result<void> Register(IScriptLanguage& language) noexcept;
    [[nodiscard]] IScriptLanguage* Find(uint32_t id) const noexcept;
    [[nodiscard]] Result<void> Unregister(uint32_t id) noexcept;

private:
    friend class ScriptGroup;
    [[nodiscard]] bool AcquireLanguage(uint32_t id) noexcept;
    void ReleaseLanguage(uint32_t id) noexcept;
    IScriptLanguage* m_languages[8]{};
    uint32_t m_activeContexts[8]{};
};

struct Slot {
    unsigned index = 0;
    uint64_t generation = 0;
    bool operator==(const Slot&) const = default;
};
class IScriptInstance {
public:
    virtual ~IScriptInstance() = default;
    [[nodiscard]] virtual const ScriptProgram& Program() const noexcept = 0;
    [[nodiscard]] virtual const ScriptStateBlock& State() const noexcept = 0;
    [[nodiscard]] virtual Result<int32_t> Call(int32_t argument, ScriptDiagnostic& diagnostic) noexcept = 0;
};

enum class Migration { LogicOnly, AddDefaults };
using FinalBinding = Result<void> (*)(const ScriptProgram&, EntityRef, const ScriptStateBlock&) noexcept;

// One owner-thread group per world and asset. Registry, languages, manager and allocator outlive all groups.
// First load reserves one instance slot and one connection slot per unit of world capacity.
// Resolve a Slot for each use. Instance borrows expire at detach, program borrows at successful reload.
class ScriptGroup {
public:
    ScriptGroup(ScriptServer& server, WorldManager& worlds, WorldKey world)
        : m_server(server), m_worlds(worlds), m_world(world) {}
    ~ScriptGroup();
    ScriptGroup(const ScriptGroup&) = delete;
    ScriptGroup& operator=(const ScriptGroup&) = delete;
    [[nodiscard]] Result<void> Load(const ScriptAsset&, ScriptDiagnostic&, Migration = Migration::LogicOnly,
                                    FinalBinding = nullptr) noexcept;
    [[nodiscard]] Result<Slot> Attach(EntityRef owner) noexcept;
    [[nodiscard]] Result<void> Detach(Slot slot) noexcept;
    [[nodiscard]] IScriptInstance* Resolve(Slot slot) noexcept;
    [[nodiscard]] Result<void> Connect(EntityRef sender, uint32_t signal, Slot receiver, Signature signature) noexcept;
    [[nodiscard]] Result<unsigned> Emit(EntityRef sender, uint32_t signal, Kind kind, int32_t argument,
                                        ScriptDiagnostic&) noexcept;
    [[nodiscard]] unsigned ConnectionCount() noexcept;

private:
    struct Instance final : IScriptInstance {
        ScriptGroup* group = nullptr;
        EntityRef owner{};
        uint64_t generation = 0;
        ScriptStateBlock state{};
        const ScriptProgram& Program() const noexcept override { return group->m_context->program; }
        const ScriptStateBlock& State() const noexcept override { return state; }
        Result<int32_t> Call(int32_t, ScriptDiagnostic&) noexcept override;
    };
    struct Signal {
        EntityRef sender{};
        uint32_t id = 0;
        Slot receiver{};
        Signature signature{};
    };
    void Prune() noexcept;
    ScriptServer& m_server;
    WorldManager& m_worlds;
    const WorldKey m_world;
    ScriptContext* m_context = nullptr;
    Array<Instance> m_instances;
    Array<Signal> m_signals;
    unsigned m_firstFree = 0;
    bool m_busy = false;
};
} // namespace nova::script
