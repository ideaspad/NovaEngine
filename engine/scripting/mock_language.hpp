#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "scripting.hpp"
#include "../extension/mock_c99_lang.h"

namespace nova::script {

inline constexpr uint32_t kMockDefaultLanguageId = 2u;
inline constexpr uint32_t kMockScoreFieldId = 7u;
inline constexpr uint32_t kMockSnapshotFixedBytes = 28u;
inline constexpr uint32_t kMockV2SnapshotFixedBytes = 40u;
inline constexpr uint32_t kMockSnapshotMaxNameBytes = 32u;
inline constexpr uint32_t kMockSnapshotMaxBytes = kMockV2SnapshotFixedBytes + kMockSnapshotMaxNameBytes;
inline constexpr uint8_t kAllScriptUsageMask = static_cast<uint8_t>(Usage::Observe | Usage::Save);

// Inline mock runtime, snapshot, call, and OOM boundary guards.
[[nodiscard]] inline bool IsMockLanguageTableReady(const NovaLanguageTableV1* table) noexcept {
    if (table == nullptr) {
        return false;
    }
    if (NovaLanguageTableV1_ValidateHeader(table, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) != NOVA_EXT_OK) {
        return false;
    }
    if (table->language_name == nullptr || table->language_name_len == 0u ||
        table->language_name_len > NOVA_EXT_MAX_LANGUAGE_NAME) {
        return false;
    }
    return table->create != nullptr && table->destroy != nullptr && table->call != nullptr && table->get != nullptr &&
           table->set != nullptr && table->snapshot != nullptr && table->restore != nullptr;
}

[[nodiscard]] constexpr bool IsValidMockAssetIdentity(uint64_t guid, uint64_t version) noexcept {
    return guid != 0u && version != 0u;
}

[[nodiscard]] constexpr bool IsValidScriptStateBlockBounds(const ScriptStateBlock& state) noexcept {
    if (state.count > kFields) {
        return false;
    }
    for (unsigned i = 0; i < state.count; ++i) {
        if (state.fields[i].id == 0u || (state.fields[i].usage & ~kAllScriptUsageMask) != 0u ||
            static_cast<uint8_t>(state.fields[i].kind) > static_cast<uint8_t>(Kind::Opaque)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (state.fields[j].id == state.fields[i].id) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidScriptSnapshotBounds(const ScriptSnapshot& snapshot) noexcept {
    if (snapshot.count > kFields) {
        return false;
    }
    for (unsigned i = 0; i < snapshot.count; ++i) {
        if (snapshot.entries[i].id == 0u) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (snapshot.entries[j].id == snapshot.entries[i].id) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidMockScoreStateBlock(const ScriptStateBlock& block) noexcept {
    return IsValidScriptStateBlockBounds(block) && block.count == 1u && block.fields[0].id == kMockScoreFieldId &&
           block.fields[0].kind == Kind::Int32;
}

[[nodiscard]] inline bool IsValidMockScoreAsset(const ScriptAsset& asset, uint64_t version) noexcept {
    return IsValidMockAssetIdentity(asset.guid, version) && asset.source.IsEmpty() &&
           asset.path == StringView("res://score.mock") && IsValidMockScoreStateBlock(asset.defaults);
}

[[nodiscard]] constexpr bool IsInt64InInt32Range(int64_t value) noexcept {
    return value >= static_cast<int64_t>(INT32_MIN) && value <= static_cast<int64_t>(INT32_MAX);
}

[[nodiscard]] constexpr bool WillInt32AddOverflow(int32_t lhs, int32_t rhs) noexcept {
    const int64_t sum = static_cast<int64_t>(lhs) + static_cast<int64_t>(rhs);
    return !IsInt64InInt32Range(sum);
}

[[nodiscard]] constexpr bool TryAddInt32Checked(int32_t lhs, int32_t rhs, int32_t& out) noexcept {
    const int64_t sum = static_cast<int64_t>(lhs) + static_cast<int64_t>(rhs);
    if (!IsInt64InInt32Range(sum)) {
        return false;
    }
    out = static_cast<int32_t>(sum);
    return true;
}

[[nodiscard]] inline bool IsValidMockCallRequest(const NovaLanguageTableV1* table, const void* instance,
                                                 StringView method, const NovaValue* args, uint32_t argCount) noexcept {
    if (table == nullptr || table->call == nullptr || instance == nullptr || method.Data() == nullptr ||
        method.IsEmpty() || method.Size() > UINT32_MAX) {
        return false;
    }
    if (argCount > 0u && args == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < argCount; ++i) {
        if (NovaValue_IsWellFormed(&args[i]) == 0u) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidMockSnapshotBuffer(const uint8_t* bytes, uint32_t capacity,
                                                       const uint32_t* outWritten) noexcept {
    if (bytes == nullptr && outWritten == nullptr) {
        return false;
    }
    if (bytes == nullptr && capacity != 0u) {
        return false;
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidMockSnapshotRestoreRange(const uint8_t* bytes, uint32_t byteCount,
                                                             bool allowV2 = true) noexcept {
    const uint32_t maxBytes = allowV2 ? kMockSnapshotMaxBytes : (kMockSnapshotFixedBytes + kMockSnapshotMaxNameBytes);
    return bytes != nullptr && byteCount >= kMockSnapshotFixedBytes && byteCount <= maxBytes;
}

[[nodiscard]] constexpr bool CanHostAcceptMockAllocation(uint32_t activeAllocCount, uint32_t activeAllocBytes,
                                                         uint32_t requestedBytes) noexcept {
    return requestedBytes > 0u && activeAllocCount < NOVA_EXT_MAX_ALLOCATIONS &&
           requestedBytes <= UINT32_MAX - activeAllocBytes;
}

[[nodiscard]] inline bool HasHostAllocationHeadroom(const NovaExtensionHost* host, uint32_t requestedBytes) noexcept {
    return host != nullptr && host->magic == NOVA_EXT_HOST_MAGIC &&
           CanHostAcceptMockAllocation(host->active_alloc_count, host->active_alloc_bytes, requestedBytes);
}

// One static C99 extension host per process. Keep it alive through the last group.
class MockLanguage final : public IScriptLanguage {
public:
    explicit MockLanguage(uint32_t id = kMockDefaultLanguageId) noexcept : m_id(id) {}
    ~MockLanguage() override;
    MockLanguage(const MockLanguage&) = delete;
    MockLanguage& operator=(const MockLanguage&) = delete;
    MockLanguage(MockLanguage&&) = delete;
    MockLanguage& operator=(MockLanguage&&) = delete;
    uint32_t Id() const noexcept override { return m_id; }
    StringView Name() const noexcept override { return NOVA_MOCK_LANGUAGE_NAME; }
    bool SupportsMigration() const noexcept override { return false; }
    [[nodiscard]] Result<void> Initialize() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept {
        return m_table != nullptr && m_host.magic == NOVA_EXT_HOST_MAGIC;
    }
    [[nodiscard]] bool HasCompleteRuntimeTable() const noexcept { return IsMockLanguageTableReady(m_table); }
    [[nodiscard]] const NovaLanguageTableV1* LanguageTable() const noexcept { return m_table; }
    [[nodiscard]] uint32_t Outstanding() const noexcept {
        return m_host.magic == NOVA_EXT_HOST_MAGIC ? NovaExtensionHost_ActiveAllocCount(&m_host) : 0u;
    }
    [[nodiscard]] uint32_t OutstandingBytes() const noexcept {
        return m_host.magic == NOVA_EXT_HOST_MAGIC ? NovaExtensionHost_ActiveAllocBytes(&m_host) : 0u;
    }
    [[nodiscard]] bool HasZeroLeaks() const noexcept { return Outstanding() == 0u && OutstandingBytes() == 0u; }
    [[nodiscard]] bool HasAllocationHeadroom(uint32_t requestedBytes) const noexcept {
        return HasHostAllocationHeadroom(&m_host, requestedBytes);
    }
    Result<ScriptContext*> Prepare(const ScriptAsset&, uint64_t, WorldKey, ScriptDiagnostic&) noexcept override;

private:
    uint32_t m_id;
    NovaExtensionHost m_host{};
    NovaExtensionToken m_token{};
    const NovaLanguageTableV1* m_table = nullptr;
};

// ABI / layout, enum, ownership, and constexpr guard invariants (portable across x64 and wasm32).
static_assert(std::is_final_v<MockLanguage> && std::is_base_of_v<IScriptLanguage, MockLanguage>,
              "MockLanguage must remain a final IScriptLanguage implementation");
static_assert(std::is_abstract_v<IScriptLanguage> && std::has_virtual_destructor_v<IScriptLanguage> &&
                      std::has_virtual_destructor_v<MockLanguage>,
              "IScriptLanguage and MockLanguage must maintain virtual destructors");
static_assert(!std::is_copy_constructible_v<MockLanguage> && !std::is_copy_assignable_v<MockLanguage> &&
                      !std::is_move_constructible_v<MockLanguage> && !std::is_move_assignable_v<MockLanguage>,
              "MockLanguage must remain non-copyable and non-movable");
static_assert(std::is_abstract_v<ScriptContext> && std::has_virtual_destructor_v<ScriptContext> &&
                      !std::is_copy_constructible_v<ScriptContext> && !std::is_copy_assignable_v<ScriptContext>,
              "ScriptContext must remain a non-copyable abstract base");
static_assert(std::is_abstract_v<IScriptInstance> && std::has_virtual_destructor_v<IScriptInstance>,
              "IScriptInstance must remain a polymorphic interface");
static_assert(!std::is_copy_constructible_v<ScriptGroup> && !std::is_copy_assignable_v<ScriptGroup> &&
                      !std::is_move_constructible_v<ScriptGroup> && !std::is_move_assignable_v<ScriptGroup>,
              "ScriptGroup must remain non-copyable and non-movable");

static_assert(sizeof(Kind) == 1u && std::is_same_v<std::underlying_type_t<Kind>, uint8_t> &&
                      static_cast<uint8_t>(Kind::Int32) == 0u && static_cast<uint8_t>(Kind::Opaque) == 1u,
              "Kind enum ABI mismatch");
static_assert(sizeof(Usage) == 1u && std::is_same_v<std::underlying_type_t<Usage>, uint8_t> &&
                      static_cast<uint8_t>(Usage::Observe) == 1u && static_cast<uint8_t>(Usage::Save) == 2u,
              "Usage enum ABI mismatch");

static_assert(std::is_standard_layout_v<Field> && std::is_trivially_copyable_v<Field> &&
                      std::is_trivially_destructible_v<Field> && sizeof(Field) == 12u && alignof(Field) == 4u,
              "Field ABI layout mismatch");
static_assert(std::is_standard_layout_v<ScriptStateBlock> && std::is_trivially_copyable_v<ScriptStateBlock> &&
                      std::is_trivially_destructible_v<ScriptStateBlock> && sizeof(ScriptStateBlock) == 208u &&
                      alignof(ScriptStateBlock) == 8u,
              "ScriptStateBlock ABI layout mismatch");
static_assert(std::is_standard_layout_v<ScriptSnapshot> && std::is_trivially_copyable_v<ScriptSnapshot> &&
                      std::is_trivially_destructible_v<ScriptSnapshot> && sizeof(ScriptSnapshot) == 144u &&
                      alignof(ScriptSnapshot) == 8u,
              "ScriptSnapshot ABI layout mismatch");
static_assert(std::is_standard_layout_v<Signature> && std::is_trivially_copyable_v<Signature> &&
                      std::is_trivially_destructible_v<Signature> && sizeof(Signature) == 8u &&
                      alignof(Signature) == 4u,
              "Signature ABI layout mismatch");
static_assert(std::is_standard_layout_v<Slot> && std::is_trivially_copyable_v<Slot> &&
                      std::is_trivially_destructible_v<Slot> && sizeof(Slot) == 16u && alignof(Slot) == 8u,
              "Slot ABI layout mismatch");

static_assert(NOVA_EXT_ABI_MAJOR == 1u && NOVA_EXT_ABI_MINOR == 0u && NOVA_MOCK_OWNER_DOMAIN == 2u &&
                      NOVA_MOCK_V2_OWNER_DOMAIN == 3u && NOVA_EXT_MAX_LANGUAGES == 8u &&
                      NOVA_EXT_MAX_ALLOCATIONS == 64u,
              "C99 mock extension ABI constants must not drift");
static_assert(std::is_standard_layout_v<NovaValue> && std::is_trivially_copyable_v<NovaValue> &&
                      std::is_standard_layout_v<NovaExtensionInitInfo> &&
                      std::is_trivially_copyable_v<NovaExtensionInitInfo> &&
                      std::is_standard_layout_v<NovaLanguageTableV1> &&
                      std::is_trivially_copyable_v<NovaLanguageTableV1> &&
                      std::is_standard_layout_v<NovaExtensionHost> && std::is_standard_layout_v<NovaExtensionToken>,
              "C99 extension ABI structs must remain standard layout");

static_assert(IsValidMockAssetIdentity(1u, 1u) && !IsValidMockAssetIdentity(0u, 1u) &&
              !IsValidMockAssetIdentity(1u, 0u));
static_assert(!WillInt32AddOverflow(10, 20) && WillInt32AddOverflow(INT32_MAX, 1) &&
              WillInt32AddOverflow(INT32_MIN, -1));
static_assert(IsInt64InInt32Range(INT32_MAX) && IsInt64InInt32Range(INT32_MIN) &&
              !IsInt64InInt32Range(static_cast<int64_t>(INT32_MAX) + 1) &&
              !IsInt64InInt32Range(static_cast<int64_t>(INT32_MIN) - 1));
static_assert(!IsValidMockSnapshotBuffer(nullptr, 0u, nullptr) &&
              !IsValidMockSnapshotBuffer(nullptr, 16u, nullptr));
static_assert(!IsValidMockSnapshotRestoreRange(nullptr, kMockSnapshotFixedBytes));
static_assert(CanHostAcceptMockAllocation(0u, 0u, 64u) &&
              !CanHostAcceptMockAllocation(NOVA_EXT_MAX_ALLOCATIONS, 0u, 64u) &&
              !CanHostAcceptMockAllocation(0u, UINT32_MAX - 8u, 16u) && !CanHostAcceptMockAllocation(0u, 0u, 0u));
static_assert(IsValidMockScoreStateBlock(ScriptStateBlock{42u, 1u, {{kMockScoreFieldId, 0, kAllScriptUsageMask, Kind::Int32}}}));
static_assert(!IsValidMockScoreStateBlock(ScriptStateBlock{42u, 0u, {}}));
static_assert(!IsValidScriptStateBlockBounds(ScriptStateBlock{42u, kFields + 1u, {}}));
static_assert(!IsValidScriptSnapshotBounds(ScriptSnapshot{42u, kFields + 1u, {}}));

} // namespace nova::script
