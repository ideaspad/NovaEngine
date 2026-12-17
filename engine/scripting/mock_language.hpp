#pragma once
#include "scripting.hpp"
#include "../extension/mock_c99_lang.h"

namespace nova::script {
// One static C99 extension host per process. Keep it alive through the last group.
class MockLanguage final : public IScriptLanguage {
public:
    explicit MockLanguage(uint32_t id = 2) : m_id(id) {}
    ~MockLanguage() override;
    MockLanguage(const MockLanguage&) = delete;
    MockLanguage& operator=(const MockLanguage&) = delete;
    uint32_t Id() const noexcept override { return m_id; }
    StringView Name() const noexcept override { return NOVA_MOCK_LANGUAGE_NAME; }
    bool SupportsMigration() const noexcept override { return false; }
    [[nodiscard]] Result<void> Initialize() noexcept;
    [[nodiscard]] uint32_t Outstanding() const noexcept { return NovaExtensionHost_ActiveAllocCount(&m_host); }
    Result<ScriptContext*> Prepare(const ScriptAsset&, uint64_t, WorldKey, ScriptDiagnostic&) noexcept override;

private:
    uint32_t m_id;
    NovaExtensionHost m_host{};
    NovaExtensionToken m_token{};
    const NovaLanguageTableV1* m_table = nullptr;
};
} // namespace nova::script
