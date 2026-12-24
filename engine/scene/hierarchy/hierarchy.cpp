#include "hierarchy.hpp"
#include <math.h>

namespace nova {
bool Hierarchy::Finite(const Transform2D& m) {
    return isfinite(m.m00) && isfinite(m.m01) && isfinite(m.m02) && isfinite(m.m10) && isfinite(m.m11) &&
           isfinite(m.m12);
}
const HierarchyComponent* Hierarchy::Get(EntityHandle h) const {
    if (!h.IsValid() || h.Index() >= m_nodes.Size()) {
        return nullptr;
    }
    const HierarchyComponent& node = m_nodes.Data()[h.Index()];
    return node.self == h ? &node : nullptr;
}
void Hierarchy::Attach(EntityHandle h) {
    m_nodes.Data()[h.Index()] = {};
    m_nodes.Data()[h.Index()].self = h;
    m_anyDirty = true;
    EnqueueDirtyRoot(h.Index());
}
void Hierarchy::Detach(EntityHandle h) {
    HierarchyComponent& node = m_nodes.Data()[h.Index()];
    if (node.prevSibling.IsValid()) {
        m_nodes.Data()[node.prevSibling.Index()].nextSibling = node.nextSibling;
    } else if (node.parent.IsValid()) {
        m_nodes.Data()[node.parent.Index()].firstChild = node.nextSibling;
    }
    if (node.nextSibling.IsValid()) {
        m_nodes.Data()[node.nextSibling.Index()].prevSibling = node.prevSibling;
    }
    node.parent = {};
    node.prevSibling = {};
    node.nextSibling = {};
}
void Hierarchy::RemoveLeaf(EntityHandle h) {
    Detach(h);
    m_nodes.Data()[h.Index()] = {};
}
// Bounded iterative preorder avoids recursion on a deep wasm stack.
EntityHandle Hierarchy::Next(EntityHandle root, EntityHandle current) const {
    const HierarchyComponent& node = m_nodes.Data()[current.Index()];
    if (node.firstChild.IsValid()) {
        return node.firstChild;
    }
    while (current != root) {
        const HierarchyComponent& item = m_nodes.Data()[current.Index()];
        if (item.nextSibling.IsValid()) {
            return item.nextSibling;
        }
        current = item.parent;
    }
    return {};
}
void Hierarchy::EnqueueDirtyRoot(uint32_t index) {
    if (m_dirtyRootsFull) {
        return;
    }
    if (m_dirtyRoots.Capacity() == 0u || !m_dirtyRoots.TryPushBack(index)) {
        m_dirtyRootsFull = true;
    }
}
void Hierarchy::MarkTransformDirty(EntityHandle root) {
    m_anyDirty = true;
    HierarchyComponent& rootNode = m_nodes.Data()[root.Index()];
    if (!rootNode.dirty) {
        // Walk only clean subtrees: already-dirty children already have dirty descendants,
        // keeping bottom-up ancestor edits O(N) instead of O(N^2).
        EntityHandle h = root;
        while (h.IsValid()) {
            HierarchyComponent& node = m_nodes.Data()[h.Index()];
            if (!node.dirty) {
                node.dirty = true;
                if (node.firstChild.IsValid()) {
                    h = node.firstChild;
                    continue;
                }
            }
            bool advanced = false;
            while (h != root) {
                const HierarchyComponent& item = m_nodes.Data()[h.Index()];
                if (item.nextSibling.IsValid()) {
                    h = item.nextSibling;
                    advanced = true;
                    break;
                }
                h = item.parent;
            }
            if (!advanced) {
                break;
            }
        }
    }
    EnqueueDirtyRoot(root.Index());
}
void Hierarchy::MarkTopologyDirty(EntityHandle root) {
    m_anyDirty = true;
    // Topology change requires full subtree depth recomputation even for already-dirty descendants.
    for (EntityHandle h = root; h.IsValid(); h = Next(root, h)) {
        HierarchyComponent& node = m_nodes.Data()[h.Index()];
        node.dirty = true;
        node.depth = node.parent.IsValid() ? static_cast<uint16_t>(m_nodes.Data()[node.parent.Index()].depth + 1u) : 0u;
    }
    EnqueueDirtyRoot(root.Index());
}
Result<void> Hierarchy::SetLocal(EntityHandle h, const Transform2D& matrix) {
    if (!Get(h)) {
        return scene::Fail(ErrorCode::InvalidHandle, "transform");
    }
    if (!Finite(matrix)) {
        return scene::Fail(ErrorCode::InvalidArgument, "matrix");
    }
    m_nodes.Data()[h.Index()].local = matrix;
    if (!m_nodes.Data()[h.Index()].dirty) {
        MarkTransformDirty(h);
    }
    return {};
}
Result<void> Hierarchy::SetParent(EntityHandle child, EntityHandle parent, bool keepWorld) {
    if (!Get(child) || (parent.IsValid() && !Get(parent))) {
        return scene::Fail(ErrorCode::InvalidHandle, "parent");
    }
    HierarchyComponent& node = m_nodes.Data()[child.Index()];
    if (node.parent == parent) {
        return {};
    }
    for (EntityHandle h = parent; h.IsValid(); h = m_nodes.Data()[h.Index()].parent) {
        if (child == h) {
            return scene::Fail(ErrorCode::CyclicDependency, "hierarchy");
        }
    }
    Transform2D local = node.local;
    if (keepWorld) {
        Result<unsigned> fresh = Refresh();
        if (!fresh) {
            return fresh.GetError();
        }
        Transform2D inverse;
        if (parent.IsValid() && !Get(parent)->worldMatrix.TryInverse(inverse)) {
            return scene::Fail(ErrorCode::SingularMatrix, "parent");
        }
        local = inverse.Compose(node.worldMatrix);
        if (!Finite(local)) {
            return scene::Fail(ErrorCode::Overflow, "affine inverse");
        }
        if (parent.IsValid() && !Finite(Get(parent)->worldMatrix.Compose(local))) {
            return scene::Fail(ErrorCode::Overflow, "world matrix");
        }
    }
    Detach(child);
    node.local = local;
    node.parent = parent;
    if (parent.IsValid()) {
        HierarchyComponent& target = m_nodes.Data()[parent.Index()];
        node.nextSibling = target.firstChild;
        if (node.nextSibling.IsValid()) {
            m_nodes.Data()[node.nextSibling.Index()].prevSibling = child;
        }
        target.firstChild = child;
    }
    MarkTopologyDirty(child);
    return {};
}
Result<unsigned> Hierarchy::Refresh() {
    if (!m_anyDirty) {
        return 0u;
    }
    unsigned updated = 0;
    auto refreshRoot = [&](uint32_t rootIdx) -> Result<void> {
        if (rootIdx >= m_nodes.Size()) {
            return {};
        }
        HierarchyComponent& root = m_nodes.Data()[rootIdx];
        if (!root.self.IsValid() || !root.dirty) {
            return {};
        }
        const HierarchyComponent* parent = Get(root.parent);
        if (parent && parent->dirty) {
            return {};
        }
        for (EntityHandle h = root.self; h.IsValid(); h = Next(root.self, h)) {
            HierarchyComponent& node = m_nodes.Data()[h.Index()];
            if (!node.dirty) {
                continue;
            }
            const HierarchyComponent* p = Get(node.parent);
            const Transform2D world = p ? p->worldMatrix.Compose(node.local) : node.local;
            if (!Finite(world)) {
                m_dirtyRootsFull = true;
                return scene::Fail(ErrorCode::Overflow, "world matrix", h.Index());
            }
            node.worldMatrix = world;
            node.dirty = false;
            ++updated;
        }
        return {};
    };
    if (!m_dirtyRootsFull && !m_dirtyRoots.IsEmpty()) {
        for (size_t k = 0; k < m_dirtyRoots.Size(); ++k) {
            Result<void> res = refreshRoot(m_dirtyRoots.Data()[k]);
            if (!res) {
                return res.GetError();
            }
        }
    } else {
        for (uint32_t i = 0; i < static_cast<uint32_t>(m_nodes.Size()); ++i) {
            Result<void> res = refreshRoot(i);
            if (!res) {
                return res.GetError();
            }
        }
    }
    m_dirtyRoots.Clear();
    m_dirtyRootsFull = false;
    m_anyDirty = false;
    return updated;
}
Result<unsigned> Hierarchy::RefreshAtomic(Array<HierarchyComponent>& scratch, uint32_t highWater) {
    if (!m_anyDirty) {
        return 0u;
    }
    if (scratch.Size() < m_nodes.Size()) {
        return Refresh();
    }
    constexpr uint32_t kUndoEnd = UINT32_MAX;
    const uint32_t limit = highWater < m_nodes.Size() ? highWater : static_cast<uint32_t>(m_nodes.Size());
    uint32_t undoHead = kUndoEnd;
    unsigned updated = 0;
    auto refreshRoot = [&](uint32_t rootIdx) -> Result<void> {
        if (rootIdx >= limit) {
            return {};
        }
        HierarchyComponent& root = m_nodes.Data()[rootIdx];
        if (!root.self.IsValid() || !root.dirty) {
            return {};
        }
        const HierarchyComponent* parent = Get(root.parent);
        if (parent && parent->dirty) {
            return {};
        }
        for (EntityHandle h = root.self; h.IsValid(); h = Next(root.self, h)) {
            const uint32_t idx = h.Index();
            HierarchyComponent& node = m_nodes.Data()[idx];
            if (!node.dirty) {
                continue;
            }
            const HierarchyComponent* p = Get(node.parent);
            const Transform2D world = p ? p->worldMatrix.Compose(node.local) : node.local;
            if (!Finite(world)) {
                while (undoHead != kUndoEnd) {
                    HierarchyComponent& orig = m_nodes.Data()[undoHead];
                    orig.worldMatrix = scratch.Data()[undoHead].worldMatrix;
                    orig.dirty = true;
                    undoHead = static_cast<uint32_t>(scratch.Data()[undoHead].prevSibling.raw);
                }
                return scene::Fail(ErrorCode::Overflow, "world matrix", idx);
            }
            // Record undo chain in scratch without modifying scratch.self so candidate scans stay clean.
            scratch.Data()[idx].worldMatrix = node.worldMatrix;
            scratch.Data()[idx].prevSibling.raw = undoHead;
            undoHead = idx;
            node.worldMatrix = world;
            node.dirty = false;
            ++updated;
        }
        return {};
    };
    if (!m_dirtyRootsFull && !m_dirtyRoots.IsEmpty()) {
        for (size_t k = 0; k < m_dirtyRoots.Size(); ++k) {
            Result<void> res = refreshRoot(m_dirtyRoots.Data()[k]);
            if (!res) {
                return res.GetError();
            }
        }
    } else {
        for (uint32_t i = 0; i < limit; ++i) {
            Result<void> res = refreshRoot(i);
            if (!res) {
                return res.GetError();
            }
        }
    }
    m_dirtyRoots.Clear();
    m_dirtyRootsFull = false;
    m_anyDirty = false;
    return updated;
}
Result<unsigned> Hierarchy::RefreshDry(uint32_t highWater) {
    if (!m_anyDirty) {
        return 0u;
    }
    const uint32_t limit = highWater < m_nodes.Size() ? highWater : static_cast<uint32_t>(m_nodes.Size());
    unsigned updated = 0;
    auto refreshRoot = [&](uint32_t rootIdx) -> Result<void> {
        if (rootIdx >= limit) {
            return {};
        }
        HierarchyComponent& root = m_nodes.Data()[rootIdx];
        if (!root.self.IsValid() || !root.dirty) {
            return {};
        }
        const HierarchyComponent* parent = Get(root.parent);
        if (parent && parent->dirty) {
            return {};
        }
        for (EntityHandle h = root.self; h.IsValid(); h = Next(root.self, h)) {
            HierarchyComponent& node = m_nodes.Data()[h.Index()];
            if (!node.dirty) {
                continue;
            }
            const HierarchyComponent* p = Get(node.parent);
            const Transform2D world = p ? p->worldMatrix.Compose(node.local) : node.local;
            if (!Finite(world)) {
                return scene::Fail(ErrorCode::Overflow, "world matrix", h.Index());
            }
            node.worldMatrix = world;
            node.dirty = false;
            ++updated;
        }
        return {};
    };
    if (!m_dirtyRootsFull && !m_dirtyRoots.IsEmpty()) {
        for (size_t k = 0; k < m_dirtyRoots.Size(); ++k) {
            Result<void> res = refreshRoot(m_dirtyRoots.Data()[k]);
            if (!res) {
                return res.GetError();
            }
        }
    } else {
        for (uint32_t i = 0; i < limit; ++i) {
            Result<void> res = refreshRoot(i);
            if (!res) {
                return res.GetError();
            }
        }
    }
    m_dirtyRoots.Clear();
    m_dirtyRootsFull = false;
    m_anyDirty = false;
    return updated;
}
} // namespace nova
