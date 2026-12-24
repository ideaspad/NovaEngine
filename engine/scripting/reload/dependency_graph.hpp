#pragma once

// RELOAD-01: script module dependency graph and transitive change closure.
// Pre-checks missing dependencies, unresolved imported symbols and cycles before
// any reload swap is started.

#include "reload_types.hpp"

namespace nova::reload {

struct ChangeClosure {
    Array<ModuleId> modules;
    Array<ProgramId> programs;

    ChangeClosure() noexcept = default;
    explicit ChangeClosure(AllocatorContext allocator) noexcept : modules(allocator), programs(allocator) {}
    ChangeClosure(ChangeClosure&&) noexcept = default;
    ChangeClosure& operator=(ChangeClosure&&) noexcept = default;
    ChangeClosure(const ChangeClosure&) = delete;
    ChangeClosure& operator=(const ChangeClosure&) = delete;
};

class DependencyGraph {
public:
    static constexpr uint32_t kMaxModules = 64;

    explicit DependencyGraph(AllocatorContext allocator) noexcept : m_allocator(allocator), m_modules(allocator) {}
    DependencyGraph(const DependencyGraph&) = delete;
    DependencyGraph& operator=(const DependencyGraph&) = delete;

    [[nodiscard]] Result<void> AddModule(ModuleId moduleId, ProgramId programId, StringView path,
                                         Span<const ModuleId> imports,
                                         Span<const StringView> providedSymbols,
                                         Span<const StringView> requiredSymbols,
                                         ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> Validate(ReloadDiagnostic* diagnostic = nullptr) const noexcept;
    [[nodiscard]] Result<Array<ModuleId>> ComputeTopologicalOrder(
        ReloadDiagnostic* diagnostic = nullptr) const noexcept;
    [[nodiscard]] Result<ChangeClosure> ComputeChangeClosure(Span<const ModuleId> changedModules,
                                                            ReloadDiagnostic* diagnostic = nullptr) const noexcept;
    void Clear() noexcept { m_modules.Clear(); }
    [[nodiscard]] uint32_t ModuleCount() const noexcept { return static_cast<uint32_t>(m_modules.Size()); }

private:
    struct ModuleRecord {
        ModuleId moduleId = 0;
        ProgramId programId = 0;
        String path;
        Array<ModuleId> imports;
        Array<String> providedSymbols;
        Array<String> requiredSymbols;

        explicit ModuleRecord(AllocatorContext allocator) noexcept
            : path(allocator), imports(allocator), providedSymbols(allocator), requiredSymbols(allocator) {}
        ModuleRecord(ModuleRecord&&) noexcept = default;
        ModuleRecord& operator=(ModuleRecord&&) noexcept = default;
        ModuleRecord(const ModuleRecord&) = delete;
        ModuleRecord& operator=(const ModuleRecord&) = delete;
    };

    [[nodiscard]] const ModuleRecord* FindModule(ModuleId moduleId) const noexcept;
    [[nodiscard]] int FindModuleIndex(ModuleId moduleId) const noexcept;
    [[nodiscard]] bool HasProvidedSymbol(const ModuleRecord& module, StringView symbol) const noexcept;
    [[nodiscard]] bool DetectCycle(size_t index, FixedArray<uint8_t, kMaxModules>& colors,
                                   ReloadDiagnostic* diagnostic) const noexcept;
    [[nodiscard]] Result<void> TopologicalSortSubset(const FixedArray<uint8_t, kMaxModules>& subset,
                                                     size_t subsetCount, Array<ModuleId>& output,
                                                     ReloadDiagnostic* diagnostic) const noexcept;

    AllocatorContext m_allocator;
    Array<ModuleRecord> m_modules;
};

} // namespace nova::reload
