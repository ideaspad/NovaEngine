#pragma once

#include <stdint.h>

#include "runtime2d_types.hpp"

namespace nova::runtime2d {

struct DasScriptHostImpl;

inline constexpr uint32_t kMaxScriptTombstones = 32u;

// Pure Foundation bitflags aligned with nova::PropertyFlags (ADR-0012 / C19-01 contract).
enum ScriptFieldFlags : uint32_t {
    ScriptFieldNone = 0u,
    ScriptFieldReadable = 1u << 0u,
    ScriptFieldWritable = 1u << 1u,
    ScriptFieldExport = 1u << 2u,
    ScriptFieldObserve = 1u << 3u,
    ScriptFieldTransient = 1u << 4u,
    ScriptFieldSave = 1u << 5u,
};

struct ScriptFieldDesc {
    uint64_t stableFieldId = 0u;
    uint64_t exactTypeGuid = 0u;
    int64_t defaultValue = 0;
    uint32_t flags = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve;
};

// Frozen field layout binding a single TypeGUID to ScriptFieldKV[kMaxScriptFields].
// Prevents mixing same-numbered stableFieldId values across distinct TypeGUIDs and
// enforces tombstone non-reuse and exactTypeGuid compatibility across reloads.
struct ScriptFieldSchemaDesc {
    uint64_t typeGuid = 0u;
    uint32_t fieldCount = 0u;
    ScriptFieldDesc fields[kMaxScriptFields]{};
    uint32_t tombstoneCount = 0u;
    uint64_t tombstoneFieldIds[kMaxScriptTombstones]{};
};

// Pure Foundation Pimpl facade over daScript 0.6.6 (isolated in script_bridge_das.cpp per ADR-0012).
// Public header strictly contains zero daScript headers, zero STL, and zero exceptions.
class DasScriptHost2D final : public IScriptHost2D {
public:
    DasScriptHost2D() noexcept = default;
    ~DasScriptHost2D() override;
    DasScriptHost2D(const DasScriptHost2D&) = delete;
    DasScriptHost2D& operator=(const DasScriptHost2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] Result<void> LoadSource(StringView moduleName, StringView dasSource) noexcept override;
    [[nodiscard]] Result<void> TryReload(StringView moduleName, StringView dasSource) noexcept override;
    [[nodiscard]] Result<void> Step(const ScriptTickInput& input, ScriptTickOutput& out) noexcept override;
    [[nodiscard]] Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override;
    [[nodiscard]] Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override;
    [[nodiscard]] Result<void> Reset() noexcept override;
    [[nodiscard]] uint32_t CurrentVersion() const noexcept override;
    [[nodiscard]] uint32_t BindingFailureCount() const noexcept override;

    // Unified G13/G14 IScriptWorldContext bridge (RFC-0012 Pillar 6 / WP-12).
    [[nodiscard]] bool SupportsWorldContext() const noexcept override;
    [[nodiscard]] Result<void> ResetWorld(IScriptWorldContext& world) noexcept override;
    [[nodiscard]] Result<void> StepWorld(IScriptWorldContext& world) noexcept override;
    [[nodiscard]] bool IsWorldContextProgram() const noexcept;

    // Frozen field schema binding (consumes C19-01 TypeGUID / stableFieldId / exactTypeGuid / tombstones).
    [[nodiscard]] Result<void> BindFieldSchema(const ScriptFieldSchemaDesc& schema) noexcept;
    [[nodiscard]] Result<void> ValidateSchemaCompatibility(const ScriptFieldSchemaDesc& candidateSchema) const noexcept;
    [[nodiscard]] bool HasBoundFieldSchema() const noexcept;
    [[nodiscard]] uint64_t BoundTypeGuid() const noexcept override;

    // Two-phase transactional hot reload on an isolated candidate context.
    // The old program stays active until commit. While either candidate is
    // pending, cancel or commit before Initialize, LoadSource or BindFieldSchema.
    // PrepareReloadWithSchema snapshots the fields and also blocks ImportState,
    // Step, Reset, StepWorld and ResetWorld with InvalidState. ExportState is
    // still available. Shutdown always discards the candidate and active host.
    [[nodiscard]] Result<void> PrepareReload(StringView moduleName, StringView dasSource) noexcept;
    [[nodiscard]] Result<void> PrepareReloadWithSchema(StringView moduleName, StringView dasSource,
                                                       const ScriptFieldSchemaDesc& candidateSchema) noexcept;
    [[nodiscard]] Result<void> CommitPreparedReload() noexcept;
    void CancelPreparedReload() noexcept;
    [[nodiscard]] bool HasPreparedReload() const noexcept;
    [[nodiscard]] uint32_t PreparedVersion() const noexcept;

    // P21 hot-reload generation checks & presentation protocol identity verification.
    [[nodiscard]] uint64_t ProgramGeneration() const noexcept;
    [[nodiscard]] bool IsProgramGenerationCurrent(uint64_t generation) const noexcept;
    [[nodiscard]] Result<void> ValidateTicketProgramGeneration(uint64_t ticketProgramGen) const noexcept;
    [[nodiscard]] StringView PresentationProtocolDigest() const noexcept;
    [[nodiscard]] Result<void> VerifyPresentationProtocolDigest(StringView expectedDigest) const noexcept;

    [[nodiscard]] StringView LastDiagnostic() const noexcept override;
    [[nodiscard]] StringView LastDiagnostics() const noexcept { return LastDiagnostic(); }

private:
    AllocatorContext m_allocator{};
    DasScriptHostImpl* m_impl = nullptr;
};

} // namespace nova::runtime2d
