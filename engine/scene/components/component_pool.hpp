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
            !scene::PrepareColumn(m_sparse, m_registry.Capacity(), uint32_t{kInvalidRow})) {
            // Release any partially allocated columns on mid-Reserve OOM so active bytes return to 0.
            m_data.Reset();
            m_handles.Reset();
            m_edits.Reset();
            m_sparse.Reset();
            return scene::Fail(ErrorCode::OutOfMemory, "pool");
        }
        m_limit = capacity;
        m_pendingDelta = 0;
        return {};
    }
    uint32_t Capacity() const noexcept {
        return m_limit;
    }
    size_t Size() const {
        return m_data.Size();
    }
    bool Has(EntityHandle h) const noexcept {
        return Get(h) != nullptr;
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
        const uint32_t i = m_sparse.Data()[h.Index()] & kRowMask;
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
    friend class SceneWorld;
    // Top 2 bits of m_sparse[idx] encode O(1) deferred-edit presence state while borrowed.
    // Lower 30 bits store the dense row index (or kInvalidRow), easily exceeding kWorldEntityCapacityLimit.
    static constexpr uint32_t kRowMask = 0x3FFFFFFFu;
    static constexpr uint32_t kInvalidRow = kRowMask;
    static constexpr uint32_t kPendingStateMask = 0xC0000000u;
    static constexpr uint32_t kPendingNone = 0x00000000u;
    static constexpr uint32_t kPendingAdd = 0x40000000u;
    static constexpr uint32_t kPendingRemove = 0x80000000u;
    static_assert(kWorldEntityCapacityLimit < kInvalidRow, "sparse row mask must cover world capacity");

    Result<void> Change(EntityHandle h, Optional<T> value) {
        if (m_mutating || !m_limit) {
            return scene::Fail(ErrorCode::InvalidState, "pool");
        }
        if (!m_registry.IsAlive(h)) {
            return scene::Fail(ErrorCode::InvalidHandle, "component");
        }
        uint32_t& sparseEntry = m_sparse.Data()[h.Index()];
        const uint32_t existing = sparseEntry & kRowMask;
        if (existing < Size() && m_handles.Data()[existing] != h) {
            return scene::Fail(ErrorCode::InvalidState, "retire components before entity");
        }
        const uint32_t pendingTag = sparseEntry & kPendingStateMask;
        const bool livePresent = existing < Size() && m_handles.Data()[existing] == h;
        const bool present = (pendingTag == kPendingNone) ? livePresent : (pendingTag == kPendingAdd);
        if (value.HasValue() == present) {
            return scene::Fail(present ? ErrorCode::AlreadyExists : ErrorCode::NotFound, "component");
        }
        const int64_t projected = static_cast<int64_t>(Size()) + m_pendingDelta;
        if (value && projected >= static_cast<int64_t>(m_limit)) {
            return scene::Fail(ErrorCode::OutOfCapacity, "rows");
        }
        if (!m_borrows && m_edits.IsEmpty()) {
            m_mutating = true;
            if (value) {
                const uint32_t row = static_cast<uint32_t>(Size());
                (void)m_data.TryPushBack(std::move(*value));
                (void)m_handles.TryPushBack(h);
                sparseEntry = row;
            } else {
                Erase(h);
            }
            m_mutating = false;
            return {};
        }
        const bool isAdd = value.HasValue();
        if (!m_edits.TryPushBack(Edit{h, std::move(value)})) {
            return scene::Fail(ErrorCode::OutOfCapacity, "edits");
        }
        sparseEntry = existing | (isAdd ? kPendingAdd : kPendingRemove);
        m_pendingDelta += isAdd ? 1 : -1;
        if (!m_borrows) {
            Flush();
        }
        return {};
    }
    void Flush() {
        m_mutating = true;
        for (size_t i = 0; i < m_edits.Size(); ++i) {
            m_sparse.Data()[m_edits.Data()[i].handle.Index()] &= kRowMask;
        }
        m_pendingDelta = 0;
        for (size_t i = 0; i < m_edits.Size(); ++i) {
            Edit& edit = m_edits.Data()[i];
            const EntityHandle h = edit.handle;
            if (edit.value) {
                const uint32_t row = static_cast<uint32_t>(Size());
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
        const uint32_t row = m_sparse.Data()[h.Index()] & kRowMask;
        const EntityHandle moved = m_handles.Data()[Size() - 1];
        m_sparse.Data()[h.Index()] = kInvalidRow;
        if (m_unbind) {
            m_unbind.Invoke(h, m_data.Data()[row]);
        }
        SwapRemoveResult info;
        (void)m_handles.TrySwapRemove(row, info);
        if (info.moved) {
            uint32_t& movedEntry = m_sparse.Data()[moved.Index()];
            movedEntry = (movedEntry & kPendingStateMask) | static_cast<uint32_t>(info.movedTo);
        }
        (void)m_data.TrySwapRemove(row, info);
    }
    const EntityRegistry& m_registry;
    Array<T> m_data;
    Array<EntityHandle> m_handles;
    Array<Edit> m_edits;
    Array<uint32_t> m_sparse;
    Unbind m_unbind;
    int64_t m_pendingDelta = 0;
    unsigned m_borrows = 0;
    unsigned m_limit = 0;
    bool m_mutating = false;
};
} // namespace nova
