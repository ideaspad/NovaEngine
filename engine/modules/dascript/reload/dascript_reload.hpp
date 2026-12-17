#pragma once

#include "reload_session.hpp"

namespace nova::reload {

// Source text is borrowed only for Register or synchronous PreparePrograms.
// The compiled candidate owns the text and its VM until session retirement.
struct DaScriptSource {
    ProgramId program;
    TypeGUID typeGuid;
    StringView path;
    StringView source;
    const ClassDB* frozenClassDb = nullptr;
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

    [[nodiscard]] Result<void> Register(ProgramId program, ReloadDiagnostic& diagnostic) noexcept;
    [[nodiscard]] ProgramFactory Factory() noexcept { return {this, Prepare}; }

private:
    static Result<Unique<IReloadProgram>> Prepare(void* context, ProgramId program, uint64_t version,
                                                 ReloadDiagnostic& diagnostic) noexcept;
    AllocatorContext m_allocator;
    ReloadSession& m_session;
    Span<const DaScriptSource> m_sources;
};

} // namespace nova::reload
