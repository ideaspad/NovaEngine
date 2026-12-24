#pragma once

#include <stddef.h>
#include <stdint.h>

#include <foundation.hpp>

namespace nova::e2e_script_ui {

inline constexpr uint32_t kHudProgramId = 11u;
inline constexpr uint32_t kPeerProgramId = 22u;
inline constexpr uint32_t kHudClickEventId = 17u;

inline constexpr size_t kMaxScriptPathBytes = 512u;
inline constexpr size_t kMaxScriptSourceBytes = 256u * 1024u;

inline constexpr uint64_t kFieldScore = 7ull;
inline constexpr uint64_t kFieldHp = 11ull;
inline constexpr uint64_t kFieldAlive = 19ull;
inline constexpr uint64_t kFieldBonus = 4294967303ull;
inline constexpr uint64_t kFieldCombo = 23ull;
inline constexpr uint64_t kFieldShield = 29ull;

enum class HudActionMode : int64_t {
    PanicProbe = -1,
    Normal = 1,
    Boost = 2,
};

struct HudScriptSnapshot {
    int64_t score = 0;
    int64_t hp = 0;
    bool alive = false;
    bool hasBonus = false;
    int64_t bonus = 0;
    bool hasCombo = false;
    int64_t combo = 0;
    bool hasShield = false;
    bool shield = false;
    int64_t peerScore = 0;
    bool peerHasBonus = false;
    int64_t peerBonus = 0;
    uint64_t hudVersion = 0;
    uint64_t peerVersion = 0;
    uint64_t activeSubId = 0;
    uint64_t revokedSubCount = 0;
    uint64_t currentTick = 0;
    uint32_t preparedCount = 0;
    uint32_t inFlightCalls = 0;
    uint32_t hudFieldCount = 0;
    uint64_t canceledBatches = 0;
    uint64_t failedCommits = 0;
    uint32_t lastPreservedFields = 0;
    uint32_t lastAddedFields = 0;
    uint32_t lastDroppedFields = 0;
    uint32_t signalEmitCount = 0;
};

struct ReloadDiagSnapshot {
    ErrorCode code = ErrorCode::Ok;
    uint8_t phase = 0;
    uint32_t program = 0;
    uint32_t line = 0;
    uint64_t fieldId = 0;
    char detail[320]{};
};

struct ScriptReflectStats {
    uint64_t schemaHash = 0;
    uint32_t schemaBytes = 0;
    uint32_t reflectedTypeCount = 0;
    uint32_t reflectedEnumCount = 0;
    uint32_t reflectedPropertyCount = 0;
};

// Generation-stamped UI binding token tying a UI consumer to a specific host
// lifecycle epoch, bind generation, active script version, and callback subscription.
// Any hot-reload commit, explicit revocation, or host shutdown invalidates prior handles.
struct UiBindHandle {
    uint64_t hostEpoch = 0u;
    uint64_t bindGeneration = 0u;
    uint64_t hudVersion = 0u;
    uint64_t subscriptionId = 0u;

    [[nodiscard]] bool IsValid() const noexcept {
        return hostEpoch != 0u && bindGeneration != 0u && hudVersion != 0u && subscriptionId != 0u;
    }
    [[nodiscard]] bool operator==(const UiBindHandle&) const noexcept = default;
};

struct ScriptReflectHostImpl;

// Pure Foundation-facing facade over real ClassDB + ReloadSession + daScript 0.6.6.
// Compiled in an isolated TU so engine/reflection and engine/scene EntityRef definitions never collide.
class ScriptReflectHost {
public:
    ScriptReflectHost() noexcept = default;
    ~ScriptReflectHost();
    ScriptReflectHost(const ScriptReflectHost&) = delete;
    ScriptReflectHost& operator=(const ScriptReflectHost&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, StringView v1Path, StringView v1Source,
                                          ReloadDiagSnapshot& outDiag) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] ScriptReflectStats GetReflectStats() const noexcept;
    [[nodiscard]] Result<HudScriptSnapshot> ReadHudState() const noexcept;

    // Dispatches UI action through ClassDB::CallVariantByName (validating HudActionMode enum)
    // or InvokePtrCall into ReloadSession::DispatchCallback -> real daScript .das execution.
    [[nodiscard]] Result<int64_t> DispatchActionViaReflection(int64_t rawActionMode, int64_t delta, bool usePtrCall,
                                                              ReloadDiagSnapshot& outDiag) noexcept;

    // Direct call on peer instance to confirm closure peer state and independent subscription isolation.
    [[nodiscard]] Result<int32_t> CallPeerDirect(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept;

    // Hot-reload closure lifecycle operations.
    [[nodiscard]] Result<void> PrepareClosure(StringView hudPath, StringView hudSource, StringView peerPath,
                                              StringView peerSource, ReloadDiagSnapshot& outDiag) noexcept;
    [[nodiscard]] Result<void> CommitPrepared(uint64_t nextTick, ReloadDiagSnapshot& outDiag) noexcept;
    void CancelPrepared() noexcept;

    // Drain & tick boundary guard probes.
    [[nodiscard]] Result<void> HoldCallLease(ReloadDiagSnapshot& outDiag) noexcept;
    void ReleaseCallLease() noexcept;
    [[nodiscard]] Result<void> BeginTick(ReloadDiagSnapshot& outDiag) noexcept;
    [[nodiscard]] Result<void> EndTick(ReloadDiagSnapshot& outDiag) noexcept;
    [[nodiscard]] Result<int32_t> TryRawCallHud(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept;
    [[nodiscard]] Result<uint32_t> TryRawDispatchHud(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept;

    [[nodiscard]] bool IsCallbackActive(uint64_t subscriptionId) const noexcept;
    [[nodiscard]] uint64_t ActiveSchemaAddressTag() const noexcept;

    // UI bind-handle lifecycle & stale-handle rejection.
    [[nodiscard]] Result<UiBindHandle> AcquireUiBindHandle() const noexcept;
    [[nodiscard]] bool IsUiBindHandleValid(UiBindHandle handle) const noexcept;
    [[nodiscard]] Result<void> ValidateUiBindHandle(UiBindHandle handle,
                                                    ReloadDiagSnapshot& outDiag) const noexcept;
    void RevokeUiBindings() noexcept;
    [[nodiscard]] Result<HudScriptSnapshot> ReadHudStateWithBind(UiBindHandle handle,
                                                                 ReloadDiagSnapshot& outDiag) const noexcept;
    [[nodiscard]] Result<int64_t> DispatchActionWithBind(UiBindHandle handle, int64_t rawActionMode, int64_t delta,
                                                         bool usePtrCall, ReloadDiagSnapshot& outDiag) noexcept;

private:
    AllocatorContext m_allocator{};
    ScriptReflectHostImpl* m_impl = nullptr;
    uint64_t m_hostEpoch = 0u;
};

} // namespace nova::e2e_script_ui
