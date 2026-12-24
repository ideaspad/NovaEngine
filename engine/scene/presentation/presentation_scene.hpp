#pragma once

// NovaEngine P04 Presentation Scene umbrella header.
// Public headers are 100% zero-STL per ADR-0012.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "scene_types.hpp"
#include "component_slots.hpp"
#include "presentation_hierarchy.hpp"
#include "prefab_tree.hpp"
#include "instance_pool.hpp"

namespace nova::scene {

[[nodiscard]] constexpr bool IsValidVisualScalar(VisualScalar field) noexcept {
    const uint32_t raw = static_cast<uint32_t>(field);
    return raw >= static_cast<uint32_t>(VisualScalar::LocalX) && raw <= static_cast<uint32_t>(VisualScalar::Basis11);
}

[[nodiscard]] constexpr bool IsValidSceneCommandKind(SceneCommandKind kind) noexcept {
    const uint8_t raw = static_cast<uint8_t>(kind);
    return raw >= static_cast<uint8_t>(SceneCommandKind::SpawnEntity) &&
           raw <= static_cast<uint8_t>(SceneCommandKind::SetField);
}

[[nodiscard]] inline bool IsValidVisualScalarWrite(const VisualScalarWrite& write) noexcept {
    return write.target.world != 0u && write.target.local.IsValid() && write.target.local.Generation() != 0u &&
           write.target.local.TypeTag() != 0u && IsValidVisualScalar(write.field) && isfinite(write.value) != 0;
}

// Enum ABI width and validity boundary invariants across the presentation scene umbrella.
static_assert(sizeof(ComponentCardinality) == 1u);
static_assert(sizeof(ComponentDomain) == 1u);
static_assert(sizeof(FieldValueKind) == 2u);
static_assert(sizeof(FieldAccessDomain) == 1u);
static_assert(sizeof(RefTargetDomain) == 4u);
static_assert(sizeof(SceneNotificationKind) == 1u);
static_assert(sizeof(VisualScalar) == 4u);
static_assert(sizeof(SceneCommandKind) == 1u);
static_assert(sizeof(PrefabOverrideAction) == 1u);
static_assert(sizeof(PoolSlotState) == 1u);
static_assert(sizeof(ReleaseTailPolicy) == 1u);
static_assert(sizeof(AsyncTicketState) == 1u);

static_assert(IsValidComponentCardinality(ComponentCardinality::Singleton) &&
              IsValidComponentCardinality(ComponentCardinality::MultiInstance) &&
              !IsValidComponentCardinality(static_cast<ComponentCardinality>(2u)));
static_assert(IsValidComponentDomain(ComponentDomain::Gameplay) &&
              IsValidComponentDomain(ComponentDomain::Shared) &&
              !IsValidComponentDomain(static_cast<ComponentDomain>(3u)));
static_assert(!IsValidFieldValueKind(FieldValueKind::None) && IsValidFieldValueKind(FieldValueKind::Bool) &&
              IsValidFieldValueKind(FieldValueKind::AssetRef) &&
              !IsValidFieldValueKind(static_cast<FieldValueKind>(8u)));
static_assert(IsValidFieldAccessDomain(FieldAccessDomain::Authoritative) &&
              IsValidFieldAccessDomain(FieldAccessDomain::Presentation) &&
              !IsValidFieldAccessDomain(static_cast<FieldAccessDomain>(2u)));
static_assert(IsValidRefTargetDomain(RefTargetDomain::Internal) &&
              IsValidRefTargetDomain(RefTargetDomain::ExternalScene) &&
              !IsValidRefTargetDomain(static_cast<RefTargetDomain>(2u)));
static_assert(!IsValidSceneNotificationKind(static_cast<SceneNotificationKind>(0u)) &&
              IsValidSceneNotificationKind(SceneNotificationKind::ComponentActivated) &&
              IsValidSceneNotificationKind(SceneNotificationKind::EntityDestroyed) &&
              !IsValidSceneNotificationKind(static_cast<SceneNotificationKind>(6u)));
static_assert(!IsValidVisualScalar(static_cast<VisualScalar>(0u)) && IsValidVisualScalar(VisualScalar::LocalX) &&
              IsValidVisualScalar(VisualScalar::Basis11) && !IsValidVisualScalar(static_cast<VisualScalar>(11u)));
static_assert(!IsValidSceneCommandKind(static_cast<SceneCommandKind>(0u)) &&
              IsValidSceneCommandKind(SceneCommandKind::SpawnEntity) &&
              IsValidSceneCommandKind(SceneCommandKind::SetField) &&
              !IsValidSceneCommandKind(static_cast<SceneCommandKind>(12u)));
static_assert(!IsValidPrefabOverrideAction(static_cast<PrefabOverrideAction>(0u)) &&
              IsValidPrefabOverrideAction(PrefabOverrideAction::SetField) &&
              IsValidPrefabOverrideAction(PrefabOverrideAction::SetComponentEnabled) &&
              !IsValidPrefabOverrideAction(static_cast<PrefabOverrideAction>(9u)));
static_assert(IsValidPoolSlotState(PoolSlotState::Available) && IsValidPoolSlotState(PoolSlotState::Retired) &&
              !IsValidPoolSlotState(static_cast<PoolSlotState>(5u)));
static_assert(IsValidReleaseTailPolicy(ReleaseTailPolicy::Immediate) &&
              IsValidReleaseTailPolicy(ReleaseTailPolicy::DetachTail) &&
              !IsValidReleaseTailPolicy(static_cast<ReleaseTailPolicy>(2u)));
static_assert(IsValidAsyncTicketState(AsyncTicketState::Pending) &&
              IsValidAsyncTicketState(AsyncTicketState::Failed) &&
              !IsValidAsyncTicketState(static_cast<AsyncTicketState>(4u)));

// Trivially-copyable & standard-layout ABI invariants for POD/view/snapshot records.
static_assert(std::is_trivially_copyable_v<AssetVariantRef> && std::is_standard_layout_v<AssetVariantRef>);
static_assert(std::is_trivially_copyable_v<ColorLinearRGBA> && std::is_standard_layout_v<ColorLinearRGBA> &&
              sizeof(ColorLinearRGBA) == 16u && alignof(ColorLinearRGBA) == 4u);
static_assert(std::is_trivially_copyable_v<FieldSchema> && std::is_standard_layout_v<FieldSchema>);
static_assert(std::is_trivially_copyable_v<ComponentRef> && std::is_standard_layout_v<ComponentRef> &&
              sizeof(ComponentRef) == 32u && alignof(ComponentRef) == 8u);
static_assert(std::is_trivially_copyable_v<ResolvedRefValue> && std::is_standard_layout_v<ResolvedRefValue>);
static_assert(std::is_trivially_copyable_v<FieldValueView> && std::is_standard_layout_v<FieldValueView>);
static_assert(std::is_trivially_copyable_v<SceneNotification> && std::is_standard_layout_v<SceneNotification>);
static_assert(std::is_trivially_copyable_v<BatchError> && std::is_standard_layout_v<BatchError>);
static_assert(std::is_trivially_copyable_v<ComponentRuntimeInfo> && std::is_standard_layout_v<ComponentRuntimeInfo>);
static_assert(std::is_trivially_copyable_v<VisualScalarWrite> && std::is_standard_layout_v<VisualScalarWrite>);
static_assert(std::is_trivially_copyable_v<PresentationNode> && std::is_standard_layout_v<PresentationNode>);
static_assert(std::is_trivially_copyable_v<PresentationNodeSnapshot> &&
              std::is_standard_layout_v<PresentationNodeSnapshot>);
static_assert(std::is_trivially_copyable_v<TempEntityBinding> && std::is_standard_layout_v<TempEntityBinding>);
static_assert(std::is_trivially_copyable_v<TempComponentBinding> && std::is_standard_layout_v<TempComponentBinding>);
static_assert(std::is_trivially_copyable_v<PrefabTreeDiagnostic> && std::is_standard_layout_v<PrefabTreeDiagnostic>);
static_assert(std::is_trivially_copyable_v<PrefabTreeNode> && std::is_standard_layout_v<PrefabTreeNode>);
static_assert(std::is_trivially_copyable_v<PrefabTreeComponent> && std::is_standard_layout_v<PrefabTreeComponent>);
static_assert(std::is_trivially_copyable_v<PrefabTreeRef> && std::is_standard_layout_v<PrefabTreeRef>);
static_assert(std::is_trivially_copyable_v<PrefabSourceInclude> && std::is_standard_layout_v<PrefabSourceInclude>);
static_assert(std::is_trivially_copyable_v<InstantiatedTreeNode> && std::is_standard_layout_v<InstantiatedTreeNode>);
static_assert(std::is_trivially_copyable_v<InstantiatedTreeComponent> &&
              std::is_standard_layout_v<InstantiatedTreeComponent>);
static_assert(std::is_trivially_copyable_v<PoolBucketKey> && std::is_standard_layout_v<PoolBucketKey>);
static_assert(std::is_trivially_copyable_v<PoolInstanceRef> && std::is_standard_layout_v<PoolInstanceRef>);
static_assert(std::is_trivially_copyable_v<TailLeaseRef> && std::is_standard_layout_v<TailLeaseRef>);
static_assert(std::is_trivially_copyable_v<AsyncInstantiateTicket> &&
              std::is_standard_layout_v<AsyncInstantiateTicket>);
static_assert(std::is_trivially_copyable_v<PoolInstanceState> && std::is_standard_layout_v<PoolInstanceState>);
static_assert(std::is_trivially_copyable_v<PoolBucketStats> && std::is_standard_layout_v<PoolBucketStats>);

// Default-constructed handle/descriptor validity invariants.
static_assert(!AssetVariantRef{}.IsValid() && AssetVariantRef{1u, 0u}.IsValid());
static_assert(ColorLinearRGBA::White().PremultiplyOnce() == ColorLinearRGBA::White());
static_assert(!FieldSchema{}.IsValid() &&
              FieldSchema{1u, FieldValueKind::Bool, FieldAccessDomain::Authoritative, false, true}.IsValid());
static_assert(!ComponentRef{}.IsValid());
static_assert(!ResolvedRefValue{}.IsValid());
static_assert(BatchError{}.IsOk());
static_assert(PrefabTreeDiagnostic{}.IsOk());
static_assert(!PoolBucketKey{}.IsValid());
static_assert(!PoolInstanceRef{}.IsValid());
static_assert(!TailLeaseRef{}.IsValid());
static_assert(!AsyncInstantiateTicket{}.IsValid());

// Owning move-only types must be non-copyable, nothrow-movable, and nothrow-destructible.
static_assert(!std::is_copy_constructible_v<FieldValue> && !std::is_copy_assignable_v<FieldValue> &&
              std::is_nothrow_move_constructible_v<FieldValue> && std::is_nothrow_move_assignable_v<FieldValue> &&
              std::is_nothrow_destructible_v<FieldValue>);
static_assert(!std::is_copy_constructible_v<ComponentFieldEntry> && !std::is_copy_assignable_v<ComponentFieldEntry> &&
              std::is_nothrow_move_constructible_v<ComponentFieldEntry> &&
              std::is_nothrow_move_assignable_v<ComponentFieldEntry> &&
              std::is_nothrow_destructible_v<ComponentFieldEntry>);
static_assert(!std::is_copy_constructible_v<ComponentKindDesc> && !std::is_copy_assignable_v<ComponentKindDesc> &&
              std::is_nothrow_move_constructible_v<ComponentKindDesc> &&
              std::is_nothrow_move_assignable_v<ComponentKindDesc> &&
              std::is_nothrow_destructible_v<ComponentKindDesc>);
static_assert(!std::is_copy_constructible_v<ComponentRegistry> && !std::is_copy_assignable_v<ComponentRegistry> &&
              std::is_nothrow_move_constructible_v<ComponentRegistry> &&
              std::is_nothrow_move_assignable_v<ComponentRegistry> &&
              std::is_nothrow_destructible_v<ComponentRegistry>);
static_assert(!std::is_copy_constructible_v<PresentationSnapshot> &&
              !std::is_copy_assignable_v<PresentationSnapshot> &&
              std::is_nothrow_move_constructible_v<PresentationSnapshot> &&
              std::is_nothrow_move_assignable_v<PresentationSnapshot> &&
              std::is_nothrow_destructible_v<PresentationSnapshot>);
static_assert(!std::is_copy_constructible_v<SceneCommand> && !std::is_copy_assignable_v<SceneCommand> &&
              std::is_nothrow_move_constructible_v<SceneCommand> &&
              std::is_nothrow_move_assignable_v<SceneCommand> && std::is_nothrow_destructible_v<SceneCommand>);
static_assert(!std::is_copy_constructible_v<BatchCommitReceipt> && !std::is_copy_assignable_v<BatchCommitReceipt> &&
              std::is_nothrow_move_constructible_v<BatchCommitReceipt> &&
              std::is_nothrow_move_assignable_v<BatchCommitReceipt> &&
              std::is_nothrow_destructible_v<BatchCommitReceipt>);
static_assert(!std::is_copy_constructible_v<PrefabTreeField> && !std::is_copy_assignable_v<PrefabTreeField> &&
              std::is_nothrow_move_constructible_v<PrefabTreeField> &&
              std::is_nothrow_move_assignable_v<PrefabTreeField> && std::is_nothrow_destructible_v<PrefabTreeField>);
static_assert(!std::is_copy_constructible_v<PrefabTree> && !std::is_copy_assignable_v<PrefabTree> &&
              std::is_nothrow_move_constructible_v<PrefabTree> && std::is_nothrow_move_assignable_v<PrefabTree> &&
              std::is_nothrow_destructible_v<PrefabTree>);
static_assert(!std::is_copy_constructible_v<PrefabSourceRefTarget> &&
              !std::is_copy_assignable_v<PrefabSourceRefTarget> &&
              std::is_nothrow_move_constructible_v<PrefabSourceRefTarget> &&
              std::is_nothrow_move_assignable_v<PrefabSourceRefTarget> &&
              std::is_nothrow_destructible_v<PrefabSourceRefTarget>);
static_assert(!std::is_copy_constructible_v<PrefabSourceField> && !std::is_copy_assignable_v<PrefabSourceField> &&
              std::is_nothrow_move_constructible_v<PrefabSourceField> &&
              std::is_nothrow_move_assignable_v<PrefabSourceField> &&
              std::is_nothrow_destructible_v<PrefabSourceField>);
static_assert(!std::is_copy_constructible_v<PrefabSourceComponent> &&
              !std::is_copy_assignable_v<PrefabSourceComponent> &&
              std::is_nothrow_move_constructible_v<PrefabSourceComponent> &&
              std::is_nothrow_move_assignable_v<PrefabSourceComponent> &&
              std::is_nothrow_destructible_v<PrefabSourceComponent>);
static_assert(!std::is_copy_constructible_v<PrefabSourceNode> && !std::is_copy_assignable_v<PrefabSourceNode> &&
              std::is_nothrow_move_constructible_v<PrefabSourceNode> &&
              std::is_nothrow_move_assignable_v<PrefabSourceNode> &&
              std::is_nothrow_destructible_v<PrefabSourceNode>);
static_assert(!std::is_copy_constructible_v<PrefabTreeOverride> && !std::is_copy_assignable_v<PrefabTreeOverride> &&
              std::is_nothrow_move_constructible_v<PrefabTreeOverride> &&
              std::is_nothrow_move_assignable_v<PrefabTreeOverride> &&
              std::is_nothrow_destructible_v<PrefabTreeOverride>);
static_assert(!std::is_copy_constructible_v<PrefabSourceAsset> && !std::is_copy_assignable_v<PrefabSourceAsset> &&
              std::is_nothrow_move_constructible_v<PrefabSourceAsset> &&
              std::is_nothrow_move_assignable_v<PrefabSourceAsset> &&
              std::is_nothrow_destructible_v<PrefabSourceAsset>);
static_assert(!std::is_copy_constructible_v<PrefabSourceLibrary> && !std::is_copy_assignable_v<PrefabSourceLibrary> &&
              std::is_nothrow_move_constructible_v<PrefabSourceLibrary> &&
              std::is_nothrow_move_assignable_v<PrefabSourceLibrary> &&
              std::is_nothrow_destructible_v<PrefabSourceLibrary>);
static_assert(!std::is_copy_constructible_v<PrefabTreeInstance> && !std::is_copy_assignable_v<PrefabTreeInstance> &&
              std::is_nothrow_move_constructible_v<PrefabTreeInstance> &&
              std::is_nothrow_move_assignable_v<PrefabTreeInstance> &&
              std::is_nothrow_destructible_v<PrefabTreeInstance>);

// Non-owning instantiation options descriptor remains copyable and nothrow-movable.
static_assert(std::is_copy_constructible_v<PrefabTreeInstantiateOptions> &&
              std::is_copy_assignable_v<PrefabTreeInstantiateOptions> &&
              std::is_nothrow_move_constructible_v<PrefabTreeInstantiateOptions> &&
              std::is_nothrow_move_assignable_v<PrefabTreeInstantiateOptions> &&
              std::is_nothrow_destructible_v<PrefabTreeInstantiateOptions>);

// Stateful world managers must be strictly immovable and non-copyable.
static_assert(!std::is_copy_constructible_v<ComponentSlotStore> && !std::is_copy_assignable_v<ComponentSlotStore> &&
              !std::is_move_constructible_v<ComponentSlotStore> && !std::is_move_assignable_v<ComponentSlotStore> &&
              std::is_nothrow_destructible_v<ComponentSlotStore>);
static_assert(!std::is_copy_constructible_v<PresentationScene> && !std::is_copy_assignable_v<PresentationScene> &&
              !std::is_move_constructible_v<PresentationScene> && !std::is_move_assignable_v<PresentationScene> &&
              std::is_nothrow_destructible_v<PresentationScene>);
static_assert(!std::is_copy_constructible_v<PrefabInstancePool> && !std::is_copy_assignable_v<PrefabInstancePool> &&
              !std::is_move_constructible_v<PrefabInstancePool> && !std::is_move_assignable_v<PrefabInstancePool> &&
              std::is_nothrow_destructible_v<PrefabInstancePool>);

} // namespace nova::scene
