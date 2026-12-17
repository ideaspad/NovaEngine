#pragma once
#include "../world/entity.hpp"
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
};
static_assert(std::is_trivially_copyable_v<HierarchyComponent>);
class SceneWorld;
// Slot ownership is synchronized with the registry by SceneWorld. Local handles only.
class Hierarchy {
public:
    const HierarchyComponent* Get(EntityHandle h) const;
    [[nodiscard]] Result<void> SetLocal(EntityHandle h, const Transform2D& matrix);
    [[nodiscard]] Result<void> SetParent(EntityHandle child, EntityHandle parent, bool keepWorld = false);
    [[nodiscard]] Result<unsigned> Refresh();
    static bool Finite(const Transform2D& m);

private:
    friend class SceneWorld;
    void Attach(EntityHandle h);
    void Detach(EntityHandle h);
    void RemoveLeaf(EntityHandle h);
    void Mark(EntityHandle root);
    [[nodiscard]] Result<unsigned> RefreshAtomic(Array<HierarchyComponent>& scratch, uint32_t highWater);
    [[nodiscard]] Result<unsigned> RefreshDry(uint32_t highWater);
    EntityHandle Next(EntityHandle root, EntityHandle current) const;
    Array<HierarchyComponent> m_nodes;
    bool m_anyDirty = false;
};
} // namespace nova
