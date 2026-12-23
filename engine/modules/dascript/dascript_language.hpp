#pragma once
#include "../../scripting/scripting.hpp"
#include "dascript_diagnostics.hpp"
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

    [[nodiscard]] const nova::dascript::StructuredScriptDiagnostic& LastDiagnostic() const noexcept {
        return m_lastDiagnostic;
    }
    [[nodiscard]] uint64_t LastKnownGoodGeneration() const noexcept { return m_lastKnownGoodGeneration; }

#if NOVA_DASCRIPT_DEV_INSPECT
    [[nodiscard]] bool InspectDevSnapshot(nova::dascript::DevScriptInspectSnapshot& out) const noexcept;
    [[nodiscard]] bool QueryDevErrorHistory(Span<nova::dascript::StructuredScriptDiagnostic> outEntries,
                                            uint32_t& outCount) const noexcept;
    void ResetDevErrorHistory() noexcept;
    void RegisterDevWatch(nova::dascript::DevWatchCallback callback, void* userData) noexcept;
    void UnregisterDevWatch() noexcept;
    void SetDevClock(nova::dascript::DevMonotonicClockFn clockFn, void* userData) noexcept;
#endif

private:
    friend class DasLanguageDiagnosticRecorder;

    AllocatorContext m_allocator;
    uint32_t m_id;
    nova::dascript::DasRuntimeLease m_lease;
    uint64_t m_lastKnownGoodGeneration = 0u;
    nova::dascript::StructuredScriptDiagnostic m_lastDiagnostic{};

#if NOVA_DASCRIPT_DEV_INSPECT
    struct DevInspectState {
        char activeSourceFile[128]{};
        uint64_t boundTypeGuid = 0u;
        uint32_t boundFieldCount = 0u;
        nova::dascript::DevBoundFieldInfo boundFields[kFields]{};

        uint64_t lastReloadDurationNs = 0u;
        uint64_t lastReloadGeneration = 0u;
        uint32_t reloadSuccessCount = 0u;
        uint32_t reloadFailureCount = 0u;

        uint64_t stepCount = 0u;
        uint64_t lastStepDurationNs = 0u;
        uint64_t maxStepDurationNs = 0u;
        uint64_t totalStepDurationNs = 0u;

        nova::dascript::StructuredScriptDiagnostic errorHistory[nova::dascript::kMaxDevErrorHistory]{};
        uint32_t errorHistoryHead = 0u;
        uint32_t errorHistoryCount = 0u;
        uint32_t totalErrorCount = 0u;

        nova::dascript::DevWatchCallback watchCallback = nullptr;
        void* watchUserData = nullptr;
        nova::dascript::DevMonotonicClockFn clockFn = nullptr;
        void* clockUserData = nullptr;
    };
    DevInspectState m_dev{};
#endif
};
} // namespace nova::script
