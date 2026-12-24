#pragma once
#include "../world/entity.hpp"
#include <stddef.h>
#include <stdint.h>
#include <type_traits>
namespace nova {
struct HierarchyComponent {
    EntityHandle self{};
    EntityHandle parent{};
    EntityHandle firstChild{};
    EntityHandle prevSibling{};
    EntityHandle nextSibling{};
    uint16_t depth = 0;
    Transform2D local{};
    Transform2D worldMatrix{};
    bool dirty = true;

    [[nodiscard]] constexpr bool IsAttached() const noexcept {
        return self.IsValid();
    }
    [[nodiscard]] constexpr bool HasParent() const noexcept {
        return parent.IsValid();
    }
    [[nodiscard]] constexpr bool HasChildren() const noexcept {
        return firstChild.IsValid();
    }
    [[nodiscard]] constexpr bool IsRoot() const noexcept {
        return self.IsValid() && !parent.IsValid();
    }
    [[nodiscard]] constexpr bool IsLeaf() const noexcept {
        return self.IsValid() && !firstChild.IsValid();
    }
};
static_assert(std::is_trivially_copyable_v<HierarchyComponent>);
static_assert(std::is_standard_layout_v<HierarchyComponent>);
static_assert(std::is_aggregate_v<HierarchyComponent>);
static_assert(std::is_nothrow_destructible_v<HierarchyComponent>);
static_assert(sizeof(HierarchyComponent) == 96u, "HierarchyComponent ABI size invariant");
static_assert(alignof(HierarchyComponent) == 8u, "HierarchyComponent ABI alignment invariant");
static_assert(offsetof(HierarchyComponent, self) == 0u);
static_assert(offsetof(HierarchyComponent, parent) == 8u);
static_assert(offsetof(HierarchyComponent, firstChild) == 16u);
static_assert(offsetof(HierarchyComponent, prevSibling) == 24u);
static_assert(offsetof(HierarchyComponent, nextSibling) == 32u);
static_assert(offsetof(HierarchyComponent, depth) == 40u);
static_assert(offsetof(HierarchyComponent, local) == 44u);
static_assert(offsetof(HierarchyComponent, worldMatrix) == 68u);
static_assert(offsetof(HierarchyComponent, dirty) == 92u);
static_assert(kWorldEntityCapacityLimit <= UINT16_MAX,
              "HierarchyComponent::depth (uint16_t) must cover max acyclic world depth");
static_assert(!HierarchyComponent{}.IsAttached() && !HierarchyComponent{}.HasParent() &&
              !HierarchyComponent{}.HasChildren() && !HierarchyComponent{}.IsRoot() &&
              !HierarchyComponent{}.IsLeaf() && HierarchyComponent{}.dirty);
class SceneWorld;
// Slot ownership is synchronized with the registry by SceneWorld. Local handles only.
class Hierarchy {
public:
    [[nodiscard]] const HierarchyComponent* Get(EntityHandle h) const;
    [[nodiscard]] bool Contains(EntityHandle h) const {
        return Get(h) != nullptr;
    }
    [[nodiscard]] bool HasDirtyNodes() const noexcept {
        return m_anyDirty;
    }
    [[nodiscard]] uint32_t SlotCapacity() const noexcept {
        const size_t n = m_nodes.Size();
        return n > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(n);
    }
    [[nodiscard]] Result<void> SetLocal(EntityHandle h, const Transform2D& matrix);
    [[nodiscard]] Result<void> SetParent(EntityHandle child, EntityHandle parent, bool keepWorld = false);
    [[nodiscard]] Result<unsigned> Refresh();
    [[nodiscard]] static bool Finite(const Transform2D& m);

private:
    friend class SceneWorld;
    void Attach(EntityHandle h);
    void Detach(EntityHandle h);
    void RemoveLeaf(EntityHandle h);
    void MarkTransformDirty(EntityHandle root);
    void MarkTopologyDirty(EntityHandle root);
    void EnqueueDirtyRoot(uint32_t index);
    [[nodiscard]] Result<unsigned> RefreshAtomic(Array<HierarchyComponent>& scratch, uint32_t highWater);
    [[nodiscard]] Result<unsigned> RefreshDry(uint32_t highWater);
    EntityHandle Next(EntityHandle root, EntityHandle current) const;
    Array<HierarchyComponent> m_nodes;
    Array<uint32_t> m_dirtyRoots;
    bool m_anyDirty = false;
    bool m_dirtyRootsFull = false;
};
static_assert(!std::is_copy_constructible_v<Hierarchy> && !std::is_copy_assignable_v<Hierarchy>,
              "Hierarchy must be non-copyable");
static_assert(std::is_nothrow_move_constructible_v<Hierarchy> && std::is_nothrow_move_assignable_v<Hierarchy>,
              "Hierarchy must be nothrow movable");
static_assert(std::is_nothrow_destructible_v<Hierarchy>, "Hierarchy must be nothrow destructible");
} // namespace nova
