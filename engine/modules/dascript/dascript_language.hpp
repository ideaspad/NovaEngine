#pragma once
#include "../../scripting/scripting.hpp"
#include "dascript_runtime_lease.hpp"

namespace nova::script {
// Single owner thread. Contexts are released before the language and allocator.
class DaScriptLanguage final : public IScriptLanguage {
public:
    explicit DaScriptLanguage(AllocatorContext allocator, uint32_t id = 1) : m_allocator(allocator), m_id(id) {}
    ~DaScriptLanguage() override;
    DaScriptLanguage(const DaScriptLanguage&) = delete;
    DaScriptLanguage& operator=(const DaScriptLanguage&) = delete;
    uint32_t Id() const noexcept override { return m_id; }
    StringView Name() const noexcept override { return "daScript"; }
    bool SupportsMigration() const noexcept override { return true; }
    Result<ScriptContext*> Prepare(const ScriptAsset&, uint64_t, WorldKey, ScriptDiagnostic&) noexcept override;

private:
    AllocatorContext m_allocator;
    uint32_t m_id;
    nova::dascript::DasRuntimeLease m_lease;
};
} // namespace nova::script
