#include "reload_types.hpp"

#include <stdint.h>
#include <string.h>

namespace nova::reload {
namespace {

void CopyText(char* destination, size_t capacity, StringView source) noexcept {
    if (destination == nullptr || capacity == 0) {
        return;
    }
    if (source.Data() == nullptr || source.Size() == 0) {
        destination[0] = '\0';
        return;
    }
    const size_t limit = source.Size() < capacity - 1 ? source.Size() : capacity - 1;
    size_t written = 0;
    for (; written < limit; ++written) {
        if (source[written] == '\0') {
            break;
        }
        destination[written] = source[written];
    }
    destination[written] = '\0';
}

size_t TextLength(const char* text) noexcept {
    size_t length = 0;
    while (text != nullptr && text[length] != '\0') {
        ++length;
    }
    return length;
}

void CopyDiagnosticState(ReloadDiagnostic& dst, const ReloadDiagnostic& src) noexcept {
    dst.error = src.error;
    dst.phase = src.phase;
    dst.program = src.program;
    dst.module = src.module;
    dst.fieldId = src.fieldId;
    dst.line = src.line;
    memcpy(dst.file, src.file, sizeof(dst.file));
    memcpy(dst.detail, src.detail, sizeof(dst.detail));
    dst.file[sizeof(dst.file) - 1] = '\0';
    dst.detail[sizeof(dst.detail) - 1] = '\0';

    if (src.error.message.Data() != nullptr) {
        const uintptr_t msgAddr = reinterpret_cast<uintptr_t>(src.error.message.Data());
        const uintptr_t srcBegin = reinterpret_cast<uintptr_t>(src.detail);
        const uintptr_t srcEnd = srcBegin + sizeof(src.detail);
        if (msgAddr >= srcBegin && msgAddr < srcEnd) {
            const size_t offset = static_cast<size_t>(msgAddr - srcBegin);
            const size_t maxLen = sizeof(dst.detail) - 1 - offset;
            const size_t len = src.error.message.Size() < maxLen ? src.error.message.Size() : maxLen;
            dst.error.message = StringView(dst.detail + offset, len);
        }
    }
}

} // namespace

ReloadDiagnostic::ReloadDiagnostic(const ReloadDiagnostic& other) noexcept {
    CopyDiagnosticState(*this, other);
}

ReloadDiagnostic& ReloadDiagnostic::operator=(const ReloadDiagnostic& other) noexcept {
    if (this != &other) {
        CopyDiagnosticState(*this, other);
    }
    return *this;
}

ReloadDiagnostic::ReloadDiagnostic(ReloadDiagnostic&& other) noexcept {
    CopyDiagnosticState(*this, other);
}

ReloadDiagnostic& ReloadDiagnostic::operator=(ReloadDiagnostic&& other) noexcept {
    if (this != &other) {
        CopyDiagnosticState(*this, other);
    }
    return *this;
}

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
