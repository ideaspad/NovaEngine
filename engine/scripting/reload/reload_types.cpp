#include "reload_types.hpp"

namespace nova::reload {
namespace {

void CopyText(char* destination, size_t capacity, StringView source) noexcept {
    if (destination == nullptr || capacity == 0) {
        return;
    }
    const size_t limit = source.Size() < capacity - 1 ? source.Size() : capacity - 1;
    for (size_t i = 0; i < limit; ++i) {
        destination[i] = source[i];
    }
    destination[limit] = '\0';
}

size_t TextLength(const char* text) noexcept {
    size_t length = 0;
    while (text != nullptr && text[length] != '\0') {
        ++length;
    }
    return length;
}

} // namespace

const char* PhaseName(ReloadPhase phase) noexcept {
    switch (phase) {
        case ReloadPhase::None: return "None";
        case ReloadPhase::Graph: return "Graph";
        case ReloadPhase::Prepare: return "Prepare";
        case ReloadPhase::Binding: return "Binding";
        case ReloadPhase::Migration: return "Migration";
        case ReloadPhase::Drain: return "Drain";
        case ReloadPhase::Commit: return "Commit";
        case ReloadPhase::Callback: return "Callback";
        case ReloadPhase::Call: return "Call";
        case ReloadPhase::Instance: return "Instance";
    }
    return "Unknown";
}

void ClearDiagnostic(ReloadDiagnostic& diagnostic) noexcept {
    diagnostic = ReloadDiagnostic{};
}

void SetDiagnostic(ReloadDiagnostic& diagnostic, ErrorCode code, ReloadPhase phase, StringView message,
                   ProgramId program, ModuleId module, uint64_t fieldId, StringView file, uint32_t line) noexcept {
    char messageCopy[sizeof(diagnostic.detail)]{};
    char fileCopy[sizeof(diagnostic.file)]{};
    CopyText(messageCopy, sizeof(messageCopy), message);
    CopyText(fileCopy, sizeof(fileCopy), file);
    diagnostic = ReloadDiagnostic{};
    diagnostic.phase = phase;
    diagnostic.program = program;
    diagnostic.module = module;
    diagnostic.fieldId = fieldId;
    diagnostic.line = line;
    CopyText(diagnostic.detail, sizeof(diagnostic.detail), StringView(messageCopy));
    CopyText(diagnostic.file, sizeof(diagnostic.file), StringView(fileCopy));
    const size_t detailLength = TextLength(diagnostic.detail);
    diagnostic.error.code = code;
    diagnostic.error.sourceTag = StringView("Reload");
    diagnostic.error.message = StringView(diagnostic.detail, detailLength);
    diagnostic.error.position = line;
}

} // namespace nova::reload
