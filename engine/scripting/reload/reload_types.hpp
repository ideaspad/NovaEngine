#pragma once

// Transactional script hot-reload shared types (M4 TASK-005-03).
// Zero-STL: foundation + reflection value types only.

#include <foundation.hpp>

#include "value/value_types.hpp"

namespace nova::reload {

using ModuleId = uint32_t;
using ProgramId = uint32_t;
using MethodId = uint32_t;
using EventId = uint32_t;

enum class ReloadPhase : uint8_t {
    None = 0,
    Graph,
    Prepare,
    Binding,
    Migration,
    Drain,
    Commit,
    Callback,
    Call,
    Instance,
};

struct ReloadDiagnostic {
    Error error{};
    ReloadPhase phase = ReloadPhase::None;
    ProgramId program = 0;
    ModuleId module = 0;
    uint64_t fieldId = 0;
    uint32_t line = 0;
    char file[128]{};
    char detail[320]{};

    ReloadDiagnostic() noexcept = default;
    ReloadDiagnostic(const ReloadDiagnostic& other) noexcept;
    ReloadDiagnostic& operator=(const ReloadDiagnostic& other) noexcept;
    ReloadDiagnostic(ReloadDiagnostic&& other) noexcept;
    ReloadDiagnostic& operator=(ReloadDiagnostic&& other) noexcept;
    ~ReloadDiagnostic() = default;

    [[nodiscard]] bool IsOk() const noexcept { return error.IsOk(); }
};

struct MethodSignature {
    MethodId method = 0;
    VariantType argument = VariantType::Int64;
    VariantType result = VariantType::Int64;

    [[nodiscard]] bool operator==(const MethodSignature& other) const noexcept = default;
};

[[nodiscard]] const char* PhaseName(ReloadPhase phase) noexcept;
void ClearDiagnostic(ReloadDiagnostic& diagnostic) noexcept;
// Copies message/file into owned diagnostic buffers and points error.message at
// diagnostic.detail so the structured error stays valid for diagnostic's life.
void SetDiagnostic(ReloadDiagnostic& diagnostic, ErrorCode code, ReloadPhase phase, StringView message,
                   ProgramId program = 0, ModuleId module = 0, uint64_t fieldId = 0, StringView file = {},
                   uint32_t line = 0) noexcept;

} // namespace nova::reload
