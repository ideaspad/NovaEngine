#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "value/value_types.hpp"
#include "value/variant.hpp"
#include "registry/type_info.hpp"
#include "registry/class_db.hpp"
#include "registry/schema_evolution.hpp"
#include "call/call.hpp"

namespace nova {

inline constexpr uint32_t kReflectionUmbrellaApiVersion = 1u;

[[nodiscard]] constexpr bool IsKnownCompatibilityIssueKind(CompatibilityIssue::Kind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(CompatibilityIssue::Kind::PropertyTypeNarrowed);
}

[[nodiscard]] constexpr bool IsKnownSchemaChangeSeverity(SchemaChangeSeverity severity) noexcept {
    return static_cast<uint8_t>(severity) <= static_cast<uint8_t>(SchemaChangeSeverity::Breaking);
}

[[nodiscard]] constexpr bool IsKnownSchemaChangeKind(SchemaChangeKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(SchemaChangeKind::PropertyInvalidName);
}

[[nodiscard]] constexpr bool IsKnownMigrationStepKind(MigrationStepKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(MigrationStepKind::Transform);
}

[[nodiscard]] constexpr bool IsReflectionAbiHeaderCompatible(uint32_t schemaVersion, uint32_t abiMajor,
                                                             uint32_t abiMinor) noexcept {
    return schemaVersion == kApiSchemaVersion && abiMajor == kReflectionAbiMajor && abiMinor <= kReflectionAbiMinor;
}

// Cross-header reflection umbrella ABI, enum, layout, and ownership invariants.
static_assert(kApiSchemaVersion == 1u && kReflectionAbiMajor == 1u && kReflectionAbiMinor == 0u,
              "Reflection ABI constants must remain pinned at v1.0");
static_assert(kMaxMethodParameters == 16u && kMaxPropertyAliases == 8u && kVariantTypeCount == 17u,
              "Reflection capacity and Variant tag counts must not drift");

static_assert(sizeof(Variant) == 32 && alignof(Variant) == 8, "Variant ABI layout mismatch");
static_assert(!std::is_trivially_copyable_v<Variant> && std::is_nothrow_move_constructible_v<Variant> &&
                      std::is_nothrow_move_assignable_v<Variant>,
              "Variant must remain refcounted-COW with nothrow move");

static_assert(!std::is_copy_constructible_v<ClassDB> && !std::is_copy_assignable_v<ClassDB> &&
                      !std::is_move_constructible_v<ClassDB> && !std::is_move_assignable_v<ClassDB>,
              "ClassDB must remain non-copyable and non-movable");
static_assert(std::is_standard_layout_v<ClassDB::CachedType> && std::is_trivially_copyable_v<ClassDB::CachedType> &&
                      std::is_trivially_destructible_v<ClassDB::CachedType>,
              "ClassDB::CachedType must remain trivially copyable and standard layout");

static_assert(sizeof(CompatibilityIssue::Kind) == 1 &&
                      std::is_same_v<std::underlying_type_t<CompatibilityIssue::Kind>, uint8_t>,
              "CompatibilityIssue::Kind must remain 8-bit");
static_assert(static_cast<uint8_t>(CompatibilityIssue::Kind::None) == 0u &&
                      static_cast<uint8_t>(CompatibilityIssue::Kind::PropertyTypeNarrowed) == 24u,
              "CompatibilityIssue::Kind enum range mismatch");

static_assert(sizeof(SchemaChangeSeverity) == 1 &&
                      std::is_same_v<std::underlying_type_t<SchemaChangeSeverity>, uint8_t>,
              "SchemaChangeSeverity must remain 8-bit");
static_assert(static_cast<uint8_t>(SchemaChangeSeverity::Info) == 0u &&
                      static_cast<uint8_t>(SchemaChangeSeverity::Breaking) == 3u,
              "SchemaChangeSeverity enum range mismatch");

static_assert(sizeof(SchemaChangeKind) == 1 && std::is_same_v<std::underlying_type_t<SchemaChangeKind>, uint8_t>,
              "SchemaChangeKind must remain 8-bit");
static_assert(static_cast<uint8_t>(SchemaChangeKind::None) == 0u &&
                      static_cast<uint8_t>(SchemaChangeKind::PropertyInvalidName) == 33u,
              "SchemaChangeKind enum range mismatch");

static_assert(sizeof(MigrationStepKind) == 1 && std::is_same_v<std::underlying_type_t<MigrationStepKind>, uint8_t>,
              "MigrationStepKind must remain 8-bit");
static_assert(static_cast<uint8_t>(MigrationStepKind::Keep) == 0u &&
                      static_cast<uint8_t>(MigrationStepKind::Transform) == 4u,
              "MigrationStepKind enum range mismatch");

static_assert(std::is_standard_layout_v<MigrationOptions> && std::is_trivially_copyable_v<MigrationOptions> &&
                      std::is_trivially_destructible_v<MigrationOptions> && sizeof(MigrationOptions) == 4,
              "MigrationOptions must remain a 4-byte trivially copyable struct");
static_assert(!std::is_copy_constructible_v<MigrationDescriptor> && !std::is_copy_assignable_v<MigrationDescriptor> &&
                      std::is_nothrow_move_constructible_v<MigrationDescriptor> &&
                      std::is_nothrow_move_assignable_v<MigrationDescriptor>,
              "MigrationDescriptor must remain non-copyable and nothrow movable");

static_assert(IsKnownCompatibilityIssueKind(CompatibilityIssue::Kind::None) &&
              IsKnownCompatibilityIssueKind(CompatibilityIssue::Kind::PropertyTypeNarrowed) &&
              !IsKnownCompatibilityIssueKind(static_cast<CompatibilityIssue::Kind>(25u)));
static_assert(IsKnownSchemaChangeSeverity(SchemaChangeSeverity::Info) &&
              IsKnownSchemaChangeSeverity(SchemaChangeSeverity::Breaking) &&
              !IsKnownSchemaChangeSeverity(static_cast<SchemaChangeSeverity>(4u)));
static_assert(IsKnownSchemaChangeKind(SchemaChangeKind::None) &&
              IsKnownSchemaChangeKind(SchemaChangeKind::PropertyInvalidName) &&
              !IsKnownSchemaChangeKind(static_cast<SchemaChangeKind>(34u)));
static_assert(IsKnownMigrationStepKind(MigrationStepKind::Keep) &&
              IsKnownMigrationStepKind(MigrationStepKind::Transform) &&
              !IsKnownMigrationStepKind(static_cast<MigrationStepKind>(5u)));
static_assert(IsReflectionAbiHeaderCompatible(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor) &&
              !IsReflectionAbiHeaderCompatible(0u, kReflectionAbiMajor, kReflectionAbiMinor) &&
              !IsReflectionAbiHeaderCompatible(kApiSchemaVersion, kReflectionAbiMajor + 1u, 0u) &&
              !IsReflectionAbiHeaderCompatible(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor + 1u));

} // namespace nova
