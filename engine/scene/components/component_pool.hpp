#pragma once
#include "../world/entity.hpp"
#include <type_traits>
#include <utility>
namespace nova {
// Registry and allocator outlive the pool. Query objects are owner-thread borrows.
// Release every query before retiring the entity. The outermost release flushes edits.
template <class T> class ComponentPool {
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T> &&
                  std::is_nothrow_destructible_v<T>);
    struct Edit {
        EntityHandle handle;
        Optional<T> value;
    };

public:
    using Unbind = Callback<void(EntityHandle, T&)>;
    class Query {
    public:
        explicit Query(ComponentPool& pool) : m_pool(pool) {
            ++pool.m_borrows;
        }
        Query(const Query&) = delete;
        Query& operator=(const Query&) = delete;
        ~Query() {
            if (!--m_pool.m_borrows && !m_pool.m_mutating) {
                m_pool.Flush();
            }
        }
        Span<T> Data() const {
            return m_pool.m_data.AsSpan();
        }
        Span<const EntityHandle> Entities() const {
            return m_pool.m_handles.AsSpan();
        }

    private:
        ComponentPool& m_pool;
    };
    ComponentPool(const EntityRegistry& registry, AllocatorContext alloc, Unbind unbind = {})
        : m_registry(registry), m_data(alloc), m_handles(alloc), m_edits(alloc), m_sparse(alloc), m_unbind(std::move(unbind)) {}
    ~ComponentPool() {
        m_mutating = true;
        while (m_handles.Size()) {
            Erase(m_handles.Data()[m_handles.Size() - 1]);
        }
    }
    ComponentPool(const ComponentPool&) = delete;
    ComponentPool& operator=(const ComponentPool&) = delete;
    [[nodiscard]] Result<void> Reserve(unsigned capacity = kMaxEntities) {
        if (m_limit || !capacity || capacity > kWorldEntityCapacityLimit || !m_registry.Capacity()) {
            return scene::Fail(ErrorCode::InvalidArgument, "pool capacity");
        }
        if (!m_data.Reserve(capacity) || !m_handles.Reserve(capacity) || !m_edits.Reserve(capacity) ||
            !scene::PrepareColumn(m_sparse, m_registry.Capacity(), uint32_t{UINT32_MAX})) {
            // Release any partially allocated columns on mid-Reserve OOM so active bytes return to 0.
            m_data.Reset();
            m_handles.Reset();
            m_edits.Reset();
            m_sparse.Reset();
            return scene::Fail(ErrorCode::OutOfMemory, "pool");
        }
        m_limit = capacity;
        return {};
    }
    size_t Size() const {
        return m_data.Size();
    }
    bool Borrowed() const {
        return m_borrows != 0;
    }
    [[nodiscard]] Query Borrow() {
        return Query(*this);
    }
    const T* Get(EntityHandle h) const {
        if (!m_limit || !m_registry.IsAlive(h)) {
            return nullptr;
        }
        const unsigned i = m_sparse.Data()[h.Index()];
        return i < Size() && m_handles.Data()[i] == h ? m_data.Data() + i : nullptr;
    }
    T* Get(EntityHandle h) {
        return const_cast<T*>(static_cast<const ComponentPool&>(*this).Get(h));
    }
    [[nodiscard]] Result<T*> Find(EntityHandle h) {
        if (!m_registry.IsAlive(h)) {
            return scene::Fail(ErrorCode::InvalidHandle, "entity");
        }
        T* row = Get(h);
        if (!row) {
            return scene::Fail(ErrorCode::NotFound, "component");
        }
        return row;
    }
    // A failed factory never changes the sparse index or either dense column.
    [[nodiscard]] Result<void> Construct(EntityHandle h, Result<T> (*factory)(void*), void* state) {
        if (!factory) {
            return scene::Fail(ErrorCode::InvalidArgument, "factory");
        }
        Result<T> value = factory(state);
        if (!value) {
            return value.GetError();
        }
        return Add(h, std::move(value.Value()));
    }
    [[nodiscard]] Result<void> Add(EntityHandle h, T value) {
        return Change(h, Optional<T>(std::move(value)));
    }
    [[nodiscard]] Result<void> Remove(EntityHandle h) {
        return Change(h, {});
    }

private:
    Result<void> Change(EntityHandle h, Optional<T> value) {
        if (m_mutating || !m_limit) {
            return scene::Fail(ErrorCode::InvalidState, "pool");
        }
        if (!m_registry.IsAlive(h)) {
            return scene::Fail(ErrorCode::InvalidHandle, "component");
        }
        const unsigned existing = m_sparse.Data()[h.Index()];
        if (existing < Size() && m_handles.Data()[existing] != h) {
            return scene::Fail(ErrorCode::InvalidState, "retire components before entity");
        }
        bool present = Get(h) != nullptr;
        size_t projected = Size();
        for (size_t i = 0; i < m_edits.Size(); ++i) {
            const Edit& edit = m_edits.Data()[i];
            if (edit.handle == h) {
                present = edit.value.HasValue();
            }
            if (edit.value) {
                ++projected;
            } else {
                --projected;
            }
        }
        if (value.HasValue() == present) {
            return scene::Fail(present ? ErrorCode::AlreadyExists : ErrorCode::NotFound, "component");
        }
        if (value && projected >= m_limit) {
            return scene::Fail(ErrorCode::OutOfCapacity, "rows");
        }
        if (!m_edits.TryPushBack(Edit{h, std::move(value)})) {
            return scene::Fail(ErrorCode::OutOfCapacity, "edits");
        }
        if (!m_borrows) {
            Flush();
        }
        return {};
    }
    void Flush() {
        m_mutating = true;
        for (size_t i = 0; i < m_edits.Size(); ++i) {
            Edit& edit = m_edits.Data()[i];
            const EntityHandle h = edit.handle;
            if (edit.value) {
                const unsigned row = static_cast<unsigned>(Size());
                // Reserve and projected count guarantee both appends without allocation.
                (void)m_data.TryPushBack(std::move(*edit.value));
                (void)m_handles.TryPushBack(h);
                m_sparse.Data()[h.Index()] = row;
            } else {
                Erase(h);
            }
        }
        m_edits.Clear();
        m_mutating = false;
    }
    void Erase(EntityHandle h) {
        const unsigned row = m_sparse.Data()[h.Index()];
        const EntityHandle moved = m_handles.Data()[Size() - 1];
        m_sparse.Data()[h.Index()] = UINT32_MAX;
        if (m_unbind) {
            m_unbind.Invoke(h, m_data.Data()[row]);
        }
        SwapRemoveResult info;
        (void)m_handles.TrySwapRemove(row, info);
        if (info.moved) {
            m_sparse.Data()[moved.Index()] = static_cast<uint32_t>(info.movedTo);
        }
        (void)m_data.TrySwapRemove(row, info);
    }
    const EntityRegistry& m_registry;
    Array<T> m_data;
    Array<EntityHandle> m_handles;
    Array<Edit> m_edits;
    Array<uint32_t> m_sparse;
    Unbind m_unbind;
    unsigned m_borrows = 0;
    unsigned m_limit = 0;
    bool m_mutating = false;
};
} // namespace nova
