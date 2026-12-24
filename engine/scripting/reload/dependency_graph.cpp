#include "dependency_graph.hpp"

namespace nova::reload {
namespace {

size_t AppendText(char* buffer, size_t capacity, size_t at, const char* text) noexcept {
    if (text == nullptr) {
        return at;
    }
    for (size_t i = 0; text[i] != '\0' && at + 1 < capacity; ++i) {
        buffer[at++] = text[i];
    }
    buffer[at] = '\0';
    return at;
}

size_t AppendUnsigned(char* buffer, size_t capacity, size_t at, uint64_t value) noexcept {
    char digits[24]{};
    size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (count > 0u && at + 1 < capacity) {
        buffer[at++] = digits[--count];
    }
    buffer[at] = '\0';
    return at;
}

Error FailGraph(ReloadDiagnostic* diagnostic, ErrorCode code, StringView detail, ModuleId module,
                StringView file = {}) noexcept {
    if (diagnostic != nullptr) {
        SetDiagnostic(*diagnostic, code, ReloadPhase::Graph, detail, 0, module, 0, file);
        return diagnostic->error;
    }
    return Error{code, StringView("Reload"), StringView("dependency graph failure"), 0};
}

} // namespace

const DependencyGraph::ModuleRecord* DependencyGraph::FindModule(ModuleId moduleId) const noexcept {
    const int index = FindModuleIndex(moduleId);
    return index >= 0 ? m_modules.TryGet(static_cast<size_t>(index)) : nullptr;
}

int DependencyGraph::FindModuleIndex(ModuleId moduleId) const noexcept {
    for (size_t i = 0; i < m_modules.Size(); ++i) {
        if (m_modules.Data()[i].moduleId == moduleId) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool DependencyGraph::HasProvidedSymbol(const ModuleRecord& module, StringView symbol) const noexcept {
    for (size_t i = 0; i < module.providedSymbols.Size(); ++i) {
        if (module.providedSymbols.Data()[i].View() == symbol) {
            return true;
        }
    }
    return false;
}

Result<void> DependencyGraph::AddModule(ModuleId moduleId, ProgramId programId, StringView path,
                                         Span<const ModuleId> imports,
                                         Span<const StringView> providedSymbols,
                                         Span<const StringView> requiredSymbols,
                                         ReloadDiagnostic* diagnostic) noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("graph allocator unavailable"), moduleId));
    }
    if (moduleId == 0 || programId == 0 || path.IsEmpty()) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("invalid module registration"), moduleId));
    }
    if (FindModuleIndex(moduleId) >= 0) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::AlreadyExists, StringView("duplicate module id"), moduleId));
    }
    if (m_modules.Size() >= kMaxModules) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfCapacity, StringView("module graph capacity"), moduleId));
    }
    // Validate imports and symbol declarations before heap allocations so
    // malformed inputs fail cleanly without touching the allocator.
    for (size_t i = 0; i < imports.Size(); ++i) {
        const ModuleId imported = imports[i];
        if (imported == 0) {
            return Result<void>::Failure(
                FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("zero module import"), moduleId, path));
        }
        for (size_t j = 0; j < i; ++j) {
            if (imports[j] == imported) {
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::DuplicateKey, StringView("duplicate module import"), moduleId,
                              path));
            }
        }
    }
    if (imports.Size() > kMaxModules) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfCapacity, StringView("module import capacity"), moduleId, path));
    }
    for (size_t pass = 0; pass < 2; ++pass) {
        const Span<const StringView> symbols = pass == 0 ? providedSymbols : requiredSymbols;
        for (size_t i = 0; i < symbols.Size(); ++i) {
            if (symbols[i].IsEmpty() || symbols[i].Size() > 64) {
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("invalid symbol name"), moduleId,
                              path));
            }
            for (size_t j = 0; j < i; ++j) {
                if (symbols[j] == symbols[i]) {
                    return Result<void>::Failure(
                        FailGraph(diagnostic, ErrorCode::DuplicateKey, StringView("duplicate symbol declaration"),
                                  moduleId, path));
                }
            }
        }
    }

    ModuleRecord record(m_allocator);
    record.moduleId = moduleId;
    record.programId = programId;
    if (!record.path.TryAssign(path)) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("module path allocation"), moduleId));
    }
    if (!record.imports.Reserve(imports.Size()) || !record.providedSymbols.Reserve(providedSymbols.Size()) ||
        !record.requiredSymbols.Reserve(requiredSymbols.Size())) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("module dependency allocation"), moduleId));
    }
    for (size_t i = 0; i < imports.Size(); ++i) {
        if (!record.imports.TryPushBack(imports[i])) {
            return Result<void>::Failure(
                FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("module import allocation"), moduleId));
        }
    }
    for (size_t pass = 0; pass < 2; ++pass) {
        const Span<const StringView> symbols = pass == 0 ? providedSymbols : requiredSymbols;
        Array<String>& destination = pass == 0 ? record.providedSymbols : record.requiredSymbols;
        for (size_t i = 0; i < symbols.Size(); ++i) {
            String symbol(m_allocator);
            if (!symbol.TryAssign(symbols[i]) || !destination.TryPushBack(std::move(symbol))) {
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("symbol allocation"), moduleId));
            }
        }
    }
    if (!m_modules.Reserve(m_modules.Size() + 1) || !m_modules.TryPushBack(std::move(record))) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("module array allocation"), moduleId));
    }
    return Result<void>::Success();
}

bool DependencyGraph::DetectCycle(size_t index, FixedArray<uint8_t, kMaxModules>& colors,
                                  ReloadDiagnostic* diagnostic) const noexcept {
    colors[index] = 1;
    const ModuleRecord& module = m_modules.Data()[index];
    FixedArray<size_t, kMaxModules> nextIndices{};
    size_t nextCount = 0;
    for (size_t i = 0; i < module.imports.Size() && nextCount < kMaxModules; ++i) {
        const int next = FindModuleIndex(module.imports.Data()[i]);
        if (next >= 0) {
            nextIndices[nextCount++] = static_cast<size_t>(next);
        }
    }
    for (size_t i = 1; i < nextCount; ++i) {
        const size_t value = nextIndices[i];
        const ModuleId valueId = m_modules.Data()[value].moduleId;
        size_t j = i;
        while (j > 0 && m_modules.Data()[nextIndices[j - 1]].moduleId > valueId) {
            nextIndices[j] = nextIndices[j - 1];
            --j;
        }
        nextIndices[j] = value;
    }
    for (size_t i = 0; i < nextCount; ++i) {
        const size_t nextIndex = nextIndices[i];
        if (colors[nextIndex] == 1) {
            char detail[160]{};
            size_t at = AppendText(detail, sizeof(detail), 0, "dependency cycle module=");
            at = AppendUnsigned(detail, sizeof(detail), at, m_modules.Data()[nextIndex].moduleId);
            (void)at;
            (void)FailGraph(diagnostic, ErrorCode::CyclicDependency, StringView(detail),
                            m_modules.Data()[nextIndex].moduleId, m_modules.Data()[nextIndex].path.View());
            return true;
        }
        if (colors[nextIndex] == 0 && DetectCycle(nextIndex, colors, diagnostic)) {
            return true;
        }
    }
    colors[index] = 2;
    return false;
}

Result<void> DependencyGraph::Validate(ReloadDiagnostic* diagnostic) const noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("graph allocator unavailable"), 0));
    }
    const size_t count = m_modules.Size();
    if (count > kMaxModules) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfCapacity, StringView("module graph capacity"), 0));
    }
    FixedArray<size_t, kMaxModules> sortedOrder{};
    for (size_t i = 0; i < count; ++i) {
        sortedOrder[i] = i;
    }
    for (size_t i = 1; i < count; ++i) {
        const size_t value = sortedOrder[i];
        const ModuleId valueId = m_modules.Data()[value].moduleId;
        size_t j = i;
        while (j > 0 && m_modules.Data()[sortedOrder[j - 1]].moduleId > valueId) {
            sortedOrder[j] = sortedOrder[j - 1];
            --j;
        }
        sortedOrder[j] = value;
    }
    for (size_t pos = 0; pos < count; ++pos) {
        const ModuleRecord& module = m_modules.Data()[sortedOrder[pos]];
        for (size_t j = 0; j < module.imports.Size(); ++j) {
            const ModuleId imported = module.imports.Data()[j];
            if (imported == module.moduleId) {
                char detail[160]{};
                size_t at = AppendText(detail, sizeof(detail), 0, "self dependency module=");
                at = AppendUnsigned(detail, sizeof(detail), at, imported);
                (void)at;
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::CyclicDependency, StringView(detail), module.moduleId,
                              module.path.View()));
            }
            if (FindModuleIndex(imported) < 0) {
                char detail[160]{};
                size_t at = AppendText(detail, sizeof(detail), 0, "missing dependency module=");
                at = AppendUnsigned(detail, sizeof(detail), at, imported);
                (void)at;
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::MissingDependency, StringView(detail), module.moduleId,
                              module.path.View()));
            }
        }
        for (size_t s = 0; s < module.requiredSymbols.Size(); ++s) {
            const StringView symbol = module.requiredSymbols.Data()[s].View();
            bool resolved = HasProvidedSymbol(module, symbol);
            for (size_t j = 0; !resolved && j < module.imports.Size(); ++j) {
                const ModuleRecord* imported = FindModule(module.imports.Data()[j]);
                if (imported != nullptr && HasProvidedSymbol(*imported, symbol)) {
                    resolved = true;
                }
            }
            if (!resolved) {
                char detail[192]{};
                size_t at = AppendText(detail, sizeof(detail), 0, "unresolved import symbol=");
                for (size_t k = 0; k < symbol.Size() && at + 1 < sizeof(detail); ++k) {
                    detail[at++] = symbol[k];
                }
                detail[at] = '\0';
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::MissingDependency, StringView(detail), module.moduleId,
                              module.path.View()));
            }
        }
    }
    FixedArray<uint8_t, kMaxModules> colors{};
    for (size_t pos = 0; pos < count; ++pos) {
        const size_t idx = sortedOrder[pos];
        if (colors[idx] == 0 && DetectCycle(idx, colors, diagnostic)) {
            return Result<void>::Failure(
                diagnostic != nullptr ? diagnostic->error
                                      : Error{ErrorCode::CyclicDependency, StringView("Reload"),
                                              StringView("dependency cycle"), 0});
        }
    }
    return Result<void>::Success();
}

Result<void> DependencyGraph::TopologicalSortSubset(const FixedArray<uint8_t, kMaxModules>& subset,
                                                    size_t subsetCount, Array<ModuleId>& output,
                                                    ReloadDiagnostic* diagnostic) const noexcept {
    const size_t count = m_modules.Size();
    if (subsetCount == 0) {
        return Result<void>::Success();
    }
    if (!output.Reserve(subsetCount)) {
        return Result<void>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure module allocation"), 0));
    }
    FixedArray<uint32_t, kMaxModules> inDegree{};
    for (size_t i = 0; i < count; ++i) {
        if (subset[i] == 0) {
            continue;
        }
        const ModuleRecord& module = m_modules.Data()[i];
        uint32_t deg = 0;
        for (size_t j = 0; j < module.imports.Size(); ++j) {
            const int depIndex = FindModuleIndex(module.imports.Data()[j]);
            if (depIndex >= 0 && subset[static_cast<size_t>(depIndex)] != 0) {
                ++deg;
            }
        }
        inDegree[i] = deg;
    }
    FixedArray<uint8_t, kMaxModules> emitted{};
    for (size_t step = 0; step < subsetCount; ++step) {
        size_t best = count;
        for (size_t i = 0; i < count; ++i) {
            if (subset[i] == 0 || emitted[i] != 0 || inDegree[i] != 0) {
                continue;
            }
            if (best == count || m_modules.Data()[i].moduleId < m_modules.Data()[best].moduleId) {
                best = i;
            }
        }
        if (best == count) {
            return Result<void>::Failure(FailGraph(diagnostic, ErrorCode::CyclicDependency,
                                                   StringView("dependency cycle during topological sort"), 0));
        }
        emitted[best] = 1;
        const ModuleId emittedId = m_modules.Data()[best].moduleId;
        if (!output.TryPushBack(emittedId)) {
            return Result<void>::Failure(
                FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure module append"), 0));
        }
        for (size_t k = 0; k < count; ++k) {
            if (subset[k] == 0 || emitted[k] != 0 || inDegree[k] == 0) {
                continue;
            }
            const ModuleRecord& dependent = m_modules.Data()[k];
            for (size_t j = 0; j < dependent.imports.Size(); ++j) {
                if (dependent.imports.Data()[j] == emittedId) {
                    --inDegree[k];
                    break;
                }
            }
        }
    }
    return Result<void>::Success();
}

Result<Array<ModuleId>> DependencyGraph::ComputeTopologicalOrder(ReloadDiagnostic* diagnostic) const noexcept {
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    auto valid = Validate(diagnostic);
    if (!valid) {
        return valid.GetError();
    }
    FixedArray<uint8_t, kMaxModules> all{};
    const size_t count = m_modules.Size();
    for (size_t i = 0; i < count; ++i) {
        all[i] = 1;
    }
    Array<ModuleId> ordered(m_allocator);
    auto sorted = TopologicalSortSubset(all, count, ordered, diagnostic);
    if (!sorted) {
        return sorted.GetError();
    }
    return Result<Array<ModuleId>>::Success(std::move(ordered));
}

Result<ChangeClosure> DependencyGraph::ComputeChangeClosure(Span<const ModuleId> changedModules,
                                                            ReloadDiagnostic* diagnostic) const noexcept {
    static_assert(kMaxModules <= 64, "program dependency bitmask requires kMaxModules <= 64");
    if (diagnostic != nullptr) {
        ClearDiagnostic(*diagnostic);
    }
    auto valid = Validate(diagnostic);
    if (!valid) {
        return valid.GetError();
    }
    if (changedModules.Size() == 0) {
        return Result<ChangeClosure>::Failure(
            FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("no changed modules"), 0));
    }
    FixedArray<uint8_t, kMaxModules> affected{};
    for (size_t i = 0; i < changedModules.Size(); ++i) {
        const ModuleId changed = changedModules[i];
        if (changed == 0) {
            return Result<ChangeClosure>::Failure(
                FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("invalid zero changed module"), 0));
        }
        const int index = FindModuleIndex(changed);
        if (index < 0) {
            char detail[160]{};
            size_t at = AppendText(detail, sizeof(detail), 0, "changed module not registered=");
            at = AppendUnsigned(detail, sizeof(detail), at, changed);
            (void)at;
            return Result<ChangeClosure>::Failure(
                FailGraph(diagnostic, ErrorCode::MissingDependency, StringView(detail), changed));
        }
        affected[static_cast<size_t>(index)] = 1;
    }
    const size_t count = m_modules.Size();
    bool changedAny = true;
    while (changedAny) {
        changedAny = false;
        for (size_t i = 0; i < count; ++i) {
            if (affected[i] != 0) {
                continue;
            }
            const ModuleRecord& module = m_modules.Data()[i];
            for (size_t j = 0; j < module.imports.Size(); ++j) {
                const int importedIndex = FindModuleIndex(module.imports.Data()[j]);
                if (importedIndex >= 0 && affected[static_cast<size_t>(importedIndex)] != 0) {
                    affected[i] = 1;
                    changedAny = true;
                    break;
                }
            }
        }
        for (size_t i = 0; i < count; ++i) {
            if (affected[i] != 0) {
                continue;
            }
            for (size_t j = 0; j < count; ++j) {
                if (affected[j] != 0 && m_modules.Data()[j].programId == m_modules.Data()[i].programId) {
                    affected[i] = 1;
                    changedAny = true;
                    break;
                }
            }
        }
    }
    size_t affectedCount = 0;
    for (size_t i = 0; i < count; ++i) {
        if (affected[i] != 0) {
            ++affectedCount;
        }
    }
    Array<ModuleId> modules(m_allocator);
    auto sortedModules = TopologicalSortSubset(affected, affectedCount, modules, diagnostic);
    if (!sortedModules) {
        return sortedModules.GetError();
    }

    // Collect distinct affected programs and order them deterministically in
    // topological dependency order (ties broken by smallest ProgramId).
    FixedArray<ProgramId, kMaxModules> uniquePrograms{};
    size_t progCount = 0;
    auto findOrAddProgram = [&](ProgramId id) noexcept -> size_t {
        for (size_t p = 0; p < progCount; ++p) {
            if (uniquePrograms[p] == id) {
                return p;
            }
        }
        const size_t idx = progCount++;
        uniquePrograms[idx] = id;
        return idx;
    };
    for (size_t i = 0; i < modules.Size(); ++i) {
        const ModuleRecord* module = FindModule(modules.Data()[i]);
        if (module != nullptr) {
            (void)findOrAddProgram(module->programId);
        }
    }
    FixedArray<uint64_t, kMaxModules> progDependents{};
    for (size_t i = 0; i < count; ++i) {
        if (affected[i] == 0) {
            continue;
        }
        const ModuleRecord& module = m_modules.Data()[i];
        const size_t uProg = findOrAddProgram(module.programId);
        for (size_t j = 0; j < module.imports.Size(); ++j) {
            const int depIndex = FindModuleIndex(module.imports.Data()[j]);
            if (depIndex >= 0 && affected[static_cast<size_t>(depIndex)] != 0) {
                const size_t vProg = findOrAddProgram(m_modules.Data()[static_cast<size_t>(depIndex)].programId);
                if (vProg != uProg) {
                    progDependents[vProg] |= (static_cast<uint64_t>(1u) << uProg);
                }
            }
        }
    }
    FixedArray<uint32_t, kMaxModules> progInDegree{};
    for (size_t v = 0; v < progCount; ++v) {
        for (size_t u = 0; u < progCount; ++u) {
            if (((progDependents[v] >> u) & static_cast<uint64_t>(1u)) != 0u) {
                ++progInDegree[u];
            }
        }
    }
    Array<ProgramId> programs(m_allocator);
    if (!programs.Reserve(progCount)) {
        return Result<ChangeClosure>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure program allocation"), 0));
    }
    FixedArray<uint8_t, kMaxModules> progEmitted{};
    for (size_t step = 0; step < progCount; ++step) {
        size_t best = progCount;
        for (size_t u = 0; u < progCount; ++u) {
            if (progEmitted[u] != 0 || progInDegree[u] != 0) {
                continue;
            }
            if (best == progCount || uniquePrograms[u] < uniquePrograms[best]) {
                best = u;
            }
        }
        if (best == progCount) {
            // Acyclic module graphs with cross-program interleaving still emit
            // remaining programs deterministically by ascending ProgramId.
            for (size_t u = 0; u < progCount; ++u) {
                if (progEmitted[u] != 0) {
                    continue;
                }
                if (best == progCount || uniquePrograms[u] < uniquePrograms[best]) {
                    best = u;
                }
            }
        }
        progEmitted[best] = 1;
        if (!programs.TryPushBack(uniquePrograms[best])) {
            return Result<ChangeClosure>::Failure(
                FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure program append"), 0));
        }
        for (size_t w = 0; w < progCount; ++w) {
            if (progEmitted[w] == 0 && ((progDependents[best] >> w) & static_cast<uint64_t>(1u)) != 0u &&
                progInDegree[w] > 0u) {
                --progInDegree[w];
            }
        }
    }
    ChangeClosure closure(m_allocator);
    closure.modules = std::move(modules);
    closure.programs = std::move(programs);
    return Result<ChangeClosure>::Success(std::move(closure));
}

} // namespace nova::reload
