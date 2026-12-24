#pragma once

// M4 TASK-005-03 transactional script hot-reload library (RELOAD-01..03,
// HOT-01..02). Zero-STL; rebuilds on foundation + reflection metadata.

#include "reload_types.hpp"
#include "state_schema.hpp"
#include "dependency_graph.hpp"
#include "reload_session.hpp"

namespace nova::reload {

namespace detail {

template <typename A, typename B>
inline constexpr bool kIsSame = false;
template <typename A>
inline constexpr bool kIsSame<A, A> = true;

template <typename T>
inline constexpr bool kIsCopyConstructible = requires(const T& v) { T(v); };

template <typename T>
inline constexpr bool kIsNothrowCopyConstructible = requires(const T& v) { { T(v) } noexcept; };

template <typename T>
inline constexpr bool kIsCopyAssignable = requires(T& a, const T& b) { a = b; };

template <typename T>
inline constexpr bool kIsMoveConstructible = requires(T&& v) { T(static_cast<T&&>(v)); };

template <typename T>
inline constexpr bool kIsNothrowMoveConstructible = requires(T&& v) { { T(static_cast<T&&>(v)) } noexcept; };

template <typename T>
inline constexpr bool kIsMoveAssignable = requires(T& a, T&& b) { a = static_cast<T&&>(b); };

template <typename T>
inline constexpr bool kIsNothrowMoveAssignable = requires(T& a, T&& b) { { a = static_cast<T&&>(b) } noexcept; };

} // namespace detail

inline constexpr uint32_t kReloadUmbrellaApiVersion = 1u;
inline constexpr uint32_t kMaxStateSchemaFields = 64u;
inline constexpr uint32_t kMaxMigrationDroppedIds = 16u;
inline constexpr uint32_t kReloadDiagnosticFileCapacity = 128u;
inline constexpr uint32_t kReloadDiagnosticDetailCapacity = 320u;
inline constexpr uint32_t kStateFieldNameCapacity = 64u;

// Inline state, version, tick, and boundary guards.
[[nodiscard]] constexpr bool IsKnownReloadPhase(ReloadPhase phase) noexcept {
    return static_cast<uint8_t>(phase) <= static_cast<uint8_t>(ReloadPhase::Instance);
}

[[nodiscard]] constexpr bool IsValidProgramVersion(uint64_t version) noexcept {
    return version != 0u;
}

[[nodiscard]] constexpr bool CanAdvanceProgramVersion(uint64_t currentVersion) noexcept {
    return currentVersion != 0u && currentVersion < UINT64_MAX;
}

[[nodiscard]] constexpr bool TryNextProgramVersion(uint64_t currentVersion, uint64_t& outNext) noexcept {
    if (!CanAdvanceProgramVersion(currentVersion)) {
        return false;
    }
    outNext = currentVersion + 1u;
    return true;
}

[[nodiscard]] constexpr bool IsStrictlyNewerProgramVersion(uint64_t activeVersion,
                                                           uint64_t candidateVersion) noexcept {
    return activeVersion != 0u && candidateVersion > activeVersion;
}

[[nodiscard]] constexpr bool IsValidCommitTickTransition(uint64_t currentTick, uint64_t nextTick) noexcept {
    return nextTick > currentTick;
}

[[nodiscard]] constexpr bool IsValidMethodSignature(const MethodSignature& sig) noexcept {
    return sig.method != 0u && IsSupportedVariantType(sig.argument) && IsSupportedVariantType(sig.result);
}

[[nodiscard]] constexpr bool IsValidProgramFactory(const ProgramFactory& factory) noexcept {
    return factory.prepare != nullptr;
}

[[nodiscard]] constexpr bool IsValidInstanceHandleIndex(InstanceHandle handle, size_t instanceCount) noexcept {
    return handle.index != 0u && handle.generation != 0u && static_cast<size_t>(handle.index) <= instanceCount;
}

[[nodiscard]] constexpr bool IsValidChangedModuleSpan(Span<const ModuleId> modules) noexcept {
    return modules.Size() > 0 && modules.Size() <= DependencyGraph::kMaxModules && modules.Data() != nullptr;
}

[[nodiscard]] inline bool IsValidStateFieldBasic(const StateField& field) noexcept {
    return field.stableFieldId != 0u && field.variantType != VariantType::Nil &&
           IsSupportedVariantType(field.variantType) && IsKnownPropertyFlags(field.flags) &&
           !HasForbiddenTransientSave(field.flags);
}

[[nodiscard]] inline bool IsValidStateSchemaHeader(const StateSchema& schema) noexcept {
    return schema.typeGuid != kInvalidTypeGuid && schema.FieldCount() <= kMaxStateSchemaFields;
}

[[nodiscard]] inline bool IsValidStateInstanceForSchema(const StateInstance& instance,
                                                        const StateSchema& schema) noexcept {
    return schema.typeGuid != kInvalidTypeGuid && instance.TypeGuid() == schema.typeGuid &&
           instance.FieldCount() == schema.FieldCount();
}

[[nodiscard]] constexpr bool IsValidMigrationStats(const MigrationStats& stats) noexcept {
    return stats.droppedIdCount <= kMaxMigrationDroppedIds && stats.droppedIdCount <= stats.droppedFields;
}

[[nodiscard]] inline bool CanCommitReloadSessionNow(const ReloadSession& session, uint64_t nextTick) noexcept {
    return session.HasPrepared() && session.PreparedProgramCount() > 0u && session.AtTickBoundary() &&
           session.InFlightCalls() == 0u && IsValidCommitTickTransition(session.CurrentTick(), nextTick);
}

[[nodiscard]] inline bool IsSessionIdleForReload(const ReloadSession& session) noexcept {
    return !session.HasPrepared() && session.AtTickBoundary() && session.InFlightCalls() == 0u;
}

// Cross-header reload umbrella ABI, enum, layout, and ownership invariants (portable across x64 and wasm32).
static_assert(sizeof(ModuleId) == 4u && sizeof(ProgramId) == 4u && sizeof(MethodId) == 4u && sizeof(EventId) == 4u,
              "Reload identifier widths must remain 32-bit");
static_assert(DependencyGraph::kMaxModules == 64u, "DependencyGraph module cap must remain 64");

static_assert(sizeof(ReloadPhase) == 1u && alignof(ReloadPhase) == 1u &&
                      detail::kIsSame<__underlying_type(ReloadPhase), uint8_t>,
              "ReloadPhase must remain 8-bit");
static_assert(static_cast<uint8_t>(ReloadPhase::None) == 0u && static_cast<uint8_t>(ReloadPhase::Graph) == 1u &&
                      static_cast<uint8_t>(ReloadPhase::Prepare) == 2u &&
                      static_cast<uint8_t>(ReloadPhase::Binding) == 3u &&
                      static_cast<uint8_t>(ReloadPhase::Migration) == 4u &&
                      static_cast<uint8_t>(ReloadPhase::Drain) == 5u &&
                      static_cast<uint8_t>(ReloadPhase::Commit) == 6u &&
                      static_cast<uint8_t>(ReloadPhase::Callback) == 7u &&
                      static_cast<uint8_t>(ReloadPhase::Call) == 8u &&
                      static_cast<uint8_t>(ReloadPhase::Instance) == 9u,
              "ReloadPhase enumerator values must not drift");

static_assert(__is_standard_layout(MethodSignature) && __is_trivially_copyable(MethodSignature) &&
                      __is_trivially_destructible(MethodSignature),
              "MethodSignature must remain trivially copyable and standard layout");
static_assert(sizeof(MethodSignature) == 8u && alignof(MethodSignature) == 4u, "MethodSignature ABI layout mismatch");
static_assert(offsetof(MethodSignature, method) == 0u && offsetof(MethodSignature, argument) == 4u &&
                      offsetof(MethodSignature, result) == 5u,
              "MethodSignature field offsets mismatch");

static_assert(__is_standard_layout(InstanceHandle) && __is_trivially_copyable(InstanceHandle) &&
                      __is_trivially_destructible(InstanceHandle),
              "InstanceHandle must remain trivially copyable and standard layout");
static_assert(sizeof(InstanceHandle) == 16u && alignof(InstanceHandle) == 8u, "InstanceHandle ABI layout mismatch");
static_assert(offsetof(InstanceHandle, index) == 0u && offsetof(InstanceHandle, generation) == 8u,
              "InstanceHandle field offsets mismatch");

static_assert(__is_standard_layout(ProgramFactory) && __is_trivially_copyable(ProgramFactory) &&
                      __is_trivially_destructible(ProgramFactory) && sizeof(ProgramFactory) == 2 * sizeof(void*),
              "ProgramFactory ABI layout mismatch");
static_assert(__is_standard_layout(MigrationStats) && __is_trivially_copyable(MigrationStats) &&
                      __is_trivially_destructible(MigrationStats),
              "MigrationStats must remain trivially copyable and standard layout");
static_assert(sizeof(ReloadDiagnostic::file) == kReloadDiagnosticFileCapacity &&
                      sizeof(ReloadDiagnostic::detail) == kReloadDiagnosticDetailCapacity &&
                      detail::kIsNothrowCopyConstructible<ReloadDiagnostic> &&
                      detail::kIsNothrowMoveConstructible<ReloadDiagnostic>,
              "ReloadDiagnostic buffer capacities and nothrow copy/move invariants mismatch");
static_assert(sizeof(StateField::name) == kStateFieldNameCapacity, "StateField::name buffer capacity mismatch");

static_assert(__is_abstract(IReloadProgram) && __has_virtual_destructor(IReloadProgram),
              "IReloadProgram must remain a polymorphic interface with a virtual destructor");
static_assert(!detail::kIsCopyConstructible<StateSchema> && !detail::kIsCopyAssignable<StateSchema> &&
                      detail::kIsNothrowMoveConstructible<StateSchema> &&
                      detail::kIsNothrowMoveAssignable<StateSchema>,
              "StateSchema must remain non-copyable and nothrow movable");
static_assert(!detail::kIsCopyConstructible<StateInstance> && !detail::kIsCopyAssignable<StateInstance> &&
                      detail::kIsNothrowMoveConstructible<StateInstance> &&
                      detail::kIsNothrowMoveAssignable<StateInstance>,
              "StateInstance must remain non-copyable and nothrow movable");
static_assert(!detail::kIsCopyConstructible<ChangeClosure> && !detail::kIsCopyAssignable<ChangeClosure> &&
                      detail::kIsNothrowMoveConstructible<ChangeClosure> &&
                      detail::kIsNothrowMoveAssignable<ChangeClosure>,
              "ChangeClosure must remain non-copyable and nothrow movable");
static_assert(!detail::kIsCopyConstructible<DependencyGraph> && !detail::kIsCopyAssignable<DependencyGraph> &&
                      !detail::kIsMoveConstructible<DependencyGraph> && !detail::kIsMoveAssignable<DependencyGraph>,
              "DependencyGraph must remain non-copyable and non-movable");
static_assert(!detail::kIsCopyConstructible<CallLease> && !detail::kIsCopyAssignable<CallLease> &&
                      detail::kIsNothrowMoveConstructible<CallLease> && detail::kIsNothrowMoveAssignable<CallLease>,
              "CallLease must remain non-copyable and nothrow movable");
static_assert(!detail::kIsCopyConstructible<ReloadSession> && !detail::kIsCopyAssignable<ReloadSession> &&
                      !detail::kIsMoveConstructible<ReloadSession> && !detail::kIsMoveAssignable<ReloadSession>,
              "ReloadSession must remain non-copyable and non-movable");
static_assert(!detail::kIsCopyConstructible<PreparedBatchGuard> && !detail::kIsCopyAssignable<PreparedBatchGuard> &&
                      detail::kIsNothrowMoveConstructible<PreparedBatchGuard> &&
                      detail::kIsNothrowMoveAssignable<PreparedBatchGuard>,
              "PreparedBatchGuard must remain non-copyable and nothrow movable");

static_assert(IsKnownReloadPhase(ReloadPhase::None) && IsKnownReloadPhase(ReloadPhase::Instance) &&
              !IsKnownReloadPhase(static_cast<ReloadPhase>(10u)));
static_assert(IsValidProgramVersion(1u) && !IsValidProgramVersion(0u));
static_assert(CanAdvanceProgramVersion(1u) && !CanAdvanceProgramVersion(0u) &&
              !CanAdvanceProgramVersion(UINT64_MAX));
static_assert(IsStrictlyNewerProgramVersion(1u, 2u) && !IsStrictlyNewerProgramVersion(2u, 2u) &&
              !IsStrictlyNewerProgramVersion(0u, 1u));
static_assert(IsValidCommitTickTransition(0u, 1u) && !IsValidCommitTickTransition(5u, 5u) &&
              !IsValidCommitTickTransition(5u, 4u));
static_assert(IsValidMethodSignature(MethodSignature{1u, VariantType::Int64, VariantType::Int64}) &&
              !IsValidMethodSignature(MethodSignature{0u, VariantType::Int64, VariantType::Int64}) &&
              !IsValidMethodSignature(MethodSignature{1u, VariantType::Array, VariantType::Int64}));
static_assert(!IsValidProgramFactory(ProgramFactory{}));
static_assert(!IsValidInstanceHandleIndex(InstanceHandle{}, 4u) &&
              IsValidInstanceHandleIndex(InstanceHandle{1u, 1u}, 4u) &&
              !IsValidInstanceHandleIndex(InstanceHandle{5u, 1u}, 4u));
static_assert(IsValidMigrationStats(MigrationStats{}) &&
              !IsValidMigrationStats(MigrationStats{0u, 0u, 1u, {}, 2u}) &&
              !IsValidMigrationStats(MigrationStats{0u, 0u, 32u, {}, kMaxMigrationDroppedIds + 1u}));

} // namespace nova::reload
