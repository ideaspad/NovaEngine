#pragma once

#include "../dascript_diagnostics.hpp"
#include "registry/schema_evolution.hpp"
#include "reload_session.hpp"

namespace nova::reload {

// Source text is borrowed only for Register or synchronous PreparePrograms.
// The compiled candidate owns the text and its VM until session retirement.
struct DaScriptSource {
    ProgramId program = 0u;
    TypeGUID typeGuid = kInvalidTypeGuid;
    StringView path{};
    StringView source{};
    const ClassDB* frozenClassDb = nullptr;
    CompatibilityPolicy compatibilityPolicy = CompatibilityPolicy::StrictBackward;
};

// Pure Foundation summary of the C19 schema diff evaluated during hot-reload preparation.
struct DaScriptEvolutionSummary {
    TypeGUID typeGuid = kInvalidTypeGuid;
    CompatibilityPolicy policy = CompatibilityPolicy::StrictBackward;
    bool hasDiff = false;
    bool isCompatible = true;
    bool requiresMigration = false;
    uint32_t breakingCount = 0u;
    uint32_t migrationCount = 0u;
    uint32_t additiveCount = 0u;
    uint32_t infoCount = 0u;
    uint32_t renamedWithAliasCount = 0u;
    uint32_t addedFieldCount = 0u;
    uint32_t narrowedTypeCount = 0u;
    uint32_t permissionDowngradeCount = 0u;
    uint64_t firstBreakingFieldId = 0u;
    SchemaChangeKind firstBreakingKind = SchemaChangeKind::None;
    char firstBreakingReason[192]{};
};

inline constexpr MethodSignature kDaScriptClick{1, VariantType::Int64, VariantType::Int64};

// Use on one owner thread, in a dedicated interpreter environment. Register
// and prepare against this session only. Keep the allocator alive through
// session destruction. The factory itself need not survive the prepare call.
class DaScriptReloadFactory final {
public:
    DaScriptReloadFactory(AllocatorContext allocator, ReloadSession& session,
                          Span<const DaScriptSource> sources) noexcept
        : m_allocator(allocator), m_session(session), m_sources(sources) {}

    DaScriptReloadFactory(const DaScriptReloadFactory&) = delete;
    DaScriptReloadFactory& operator=(const DaScriptReloadFactory&) = delete;

    [[nodiscard]] Result<void> Register(ProgramId program, ReloadDiagnostic& diagnostic) noexcept;
    [[nodiscard]] ProgramFactory Factory() noexcept { return {this, Prepare}; }
    [[nodiscard]] const nova::dascript::StructuredScriptDiagnostic& LastDiagnostic() const noexcept {
        return m_lastDiagnostic;
    }
    [[nodiscard]] const DaScriptEvolutionSummary& LastEvolutionSummary() const noexcept {
        return m_lastEvolution;
    }

private:
    static Result<Unique<IReloadProgram>> Prepare(void* context, ProgramId program, uint64_t version,
                                                 ReloadDiagnostic& diagnostic) noexcept;
    AllocatorContext m_allocator;
    ReloadSession& m_session;
    Span<const DaScriptSource> m_sources;
    nova::dascript::StructuredScriptDiagnostic m_lastDiagnostic{};
    DaScriptEvolutionSummary m_lastEvolution{};
};

// C19 reflection schema evolution & alias migration queries over active ReloadSession programs
// (always available in Dev and Shipping builds; pure Foundation / zero STL).
[[nodiscard]] bool QueryLastReloadEvolutionSummary(const ReloadSession& session,
                                                   DaScriptEvolutionSummary& out) noexcept;
[[nodiscard]] bool ResolveActiveFieldByNameOrAlias(const ReloadSession& session, ProgramId program,
                                                   StringView nameOrAlias, uint64_t& outStableFieldId,
                                                   bool* outMatchedViaAlias = nullptr) noexcept;
[[nodiscard]] Result<SchemaDiffReport> CompareActiveProgramSchema(const ReloadSession& session,
                                                                  ProgramId program,
                                                                  const ClassDB& candidateDb,
                                                                  CompatibilityPolicy policy,
                                                                  AllocatorContext allocator) noexcept;
[[nodiscard]] Result<String> FormatActiveProgramSchemaDiffJson(const ReloadSession& session,
                                                               ProgramId program,
                                                               const ClassDB& candidateDb,
                                                               CompatibilityPolicy policy,
                                                               AllocatorContext allocator) noexcept;
[[nodiscard]] Result<void> ExportInstanceToPropertyBag(const ReloadSession& session,
                                                       InstanceHandle instance,
                                                       ProgramId program,
                                                       PropertyBag& outBag) noexcept;
[[nodiscard]] Result<void> MigratePropertyBagForProgram(const ReloadSession& session,
                                                        ProgramId program,
                                                        const ClassDB& targetDb,
                                                        PropertyBag& record,
                                                        MigrationReport& outReport,
                                                        CompatibilityPolicy policy = CompatibilityPolicy::StrictBackward,
                                                        const MigrationOptions& options = MigrationOptions{}) noexcept;

#if NOVA_DASCRIPT_DEV_INSPECT
// Dev-only inspection helper that merges active StateSchema metadata with an instance's live Variant values.
// Strictly compiled out under NOVA_SHIPPING=1 / NOVA_DIAG_SHIPPING=1.
[[nodiscard]] bool InspectReloadInstanceDevSnapshot(const ReloadSession& session, InstanceHandle instance,
                                                    ProgramId programId,
                                                    nova::dascript::DevScriptInspectSnapshot& out) noexcept;
#endif

} // namespace nova::reload
