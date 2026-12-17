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
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Reload"),
                                           StringView("graph allocator unavailable"), 0});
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
        const ModuleId imported = imports[i];
        if (imported == 0) {
            return Result<void>::Failure(
                FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("zero module import"), moduleId,
                          record.path.View()));
        }
        for (size_t j = 0; j < i; ++j) {
            if (record.imports.Data()[j] == imported) {
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::DuplicateKey, StringView("duplicate module import"), moduleId,
                              record.path.View()));
            }
        }
        if (!record.imports.TryPushBack(imported)) {
            return Result<void>::Failure(
                FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("module import allocation"), moduleId));
        }
    }
    for (size_t pass = 0; pass < 2; ++pass) {
        const Span<const StringView> symbols = pass == 0 ? providedSymbols : requiredSymbols;
        Array<String>& destination = pass == 0 ? record.providedSymbols : record.requiredSymbols;
        for (size_t i = 0; i < symbols.Size(); ++i) {
            if (symbols[i].IsEmpty() || symbols[i].Size() > 64) {
                return Result<void>::Failure(
                    FailGraph(diagnostic, ErrorCode::InvalidArgument, StringView("invalid symbol name"), moduleId,
                              record.path.View()));
            }
            for (size_t j = 0; j < i; ++j) {
                if (symbols[j] == symbols[i]) {
                    return Result<void>::Failure(
                        FailGraph(diagnostic, ErrorCode::DuplicateKey, StringView("duplicate symbol declaration"),
                                  moduleId, record.path.View()));
                }
            }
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

bool DependencyGraph::DetectCycle(size_t index, Array<uint8_t>& colors, ReloadDiagnostic* diagnostic) const noexcept {
    colors.Data()[index] = 1;
    const ModuleRecord& module = m_modules.Data()[index];
    for (size_t i = 0; i < module.imports.Size(); ++i) {
        const int next = FindModuleIndex(module.imports.Data()[i]);
        if (next < 0) {
            continue;
        }
        const size_t nextIndex = static_cast<size_t>(next);
        if (colors.Data()[nextIndex] == 1) {
            (void)FailGraph(diagnostic, ErrorCode::CyclicDependency, StringView("dependency cycle"),
                            m_modules.Data()[nextIndex].moduleId, m_modules.Data()[nextIndex].path.View());
            return true;
        }
        if (colors.Data()[nextIndex] == 0 && DetectCycle(nextIndex, colors, diagnostic)) {
            return true;
        }
    }
    colors.Data()[index] = 2;
    return false;
}

Result<void> DependencyGraph::Validate(ReloadDiagnostic* diagnostic) const noexcept {
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Reload"),
                                           StringView("graph allocator unavailable"), 0});
    }
    for (size_t i = 0; i < m_modules.Size(); ++i) {
        const ModuleRecord& module = m_modules.Data()[i];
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
    Array<uint8_t> colors(m_allocator);
    if (!colors.Reserve(m_modules.Size())) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Reload"),
                                           StringView("cycle state allocation"), 0});
    }
    for (size_t i = 0; i < m_modules.Size(); ++i) {
        if (!colors.TryPushBack(0)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Reload"),
                                               StringView("cycle state append"), 0});
        }
    }
    for (size_t i = 0; i < m_modules.Size(); ++i) {
        if (colors.Data()[i] == 0 && DetectCycle(i, colors, diagnostic)) {
            return Result<void>::Failure(
                diagnostic != nullptr ? diagnostic->error
                                      : Error{ErrorCode::CyclicDependency, StringView("Reload"),
                                              StringView("dependency cycle"), 0});
        }
    }
    return Result<void>::Success();
}

Result<ChangeClosure> DependencyGraph::ComputeChangeClosure(Span<const ModuleId> changedModules,
                                                            ReloadDiagnostic* diagnostic) const noexcept {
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
    bool changedAny = true;
    while (changedAny) {
        changedAny = false;
        for (size_t i = 0; i < m_modules.Size(); ++i) {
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
        for (size_t i = 0; i < m_modules.Size(); ++i) {
            if (affected[i] != 0) {
                continue;
            }
            for (size_t j = 0; j < m_modules.Size(); ++j) {
                if (affected[j] != 0 && m_modules.Data()[j].programId == m_modules.Data()[i].programId) {
                    affected[i] = 1;
                    changedAny = true;
                    break;
                }
            }
        }
    }
    Array<ModuleId> modules(m_allocator);
    if (!modules.Reserve(m_modules.Size())) {
        return Result<ChangeClosure>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure module allocation"), 0));
    }
    for (size_t i = 0; i < m_modules.Size(); ++i) {
        if (affected[i] != 0) {
            if (!modules.TryPushBack(m_modules.Data()[i].moduleId)) {
                return Result<ChangeClosure>::Failure(
                    FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure module append"), 0));
            }
        }
    }
    for (size_t i = 1; i < modules.Size(); ++i) {
        ModuleId value = modules.Data()[i];
        size_t j = i;
        while (j > 0 && modules.Data()[j - 1] > value) {
            modules.Data()[j] = modules.Data()[j - 1];
            --j;
        }
        modules.Data()[j] = value;
    }
    Array<ProgramId> programs(m_allocator);
    if (!programs.Reserve(modules.Size())) {
        return Result<ChangeClosure>::Failure(
            FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure program allocation"), 0));
    }
    for (size_t i = 0; i < modules.Size(); ++i) {
        const ModuleRecord* module = FindModule(modules.Data()[i]);
        if (module == nullptr) {
            continue;
        }
        const ProgramId program = module->programId;
        bool duplicate = false;
        for (size_t j = 0; j < programs.Size(); ++j) {
            if (programs.Data()[j] == program) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate && !programs.TryPushBack(program)) {
            return Result<ChangeClosure>::Failure(
                FailGraph(diagnostic, ErrorCode::OutOfMemory, StringView("closure program append"), 0));
        }
    }
    for (size_t i = 1; i < programs.Size(); ++i) {
        ProgramId value = programs.Data()[i];
        size_t j = i;
        while (j > 0 && programs.Data()[j - 1] > value) {
            programs.Data()[j] = programs.Data()[j - 1];
            --j;
        }
        programs.Data()[j] = value;
    }
    ChangeClosure closure(m_allocator);
    closure.modules = std::move(modules);
    closure.programs = std::move(programs);
    return Result<ChangeClosure>::Success(std::move(closure));
}

} // namespace nova::reload
