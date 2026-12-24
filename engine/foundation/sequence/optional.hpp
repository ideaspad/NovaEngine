#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <new>
#include <type_traits>
#include <utility>

namespace nova {

namespace detail {

// Reset may invalidate the constructor arguments, including a nested
// reference to the active object. A copy-only type can also be staged.
template <typename T>
inline constexpr bool kNothrowTransfer = std::is_move_constructible_v<T>
                                               ? std::is_nothrow_move_constructible_v<T>
                                               : std::is_nothrow_copy_constructible_v<T>;

template <typename T>
decltype(auto) TransferSource(T& staged) noexcept {
    if constexpr (std::is_move_constructible_v<T>) {
        return std::move(staged);
    } else {
        return static_cast<const T&>(staged);
    }
}

template <typename T>
T* ConstructStaged(void* storage, T& staged) noexcept(kNothrowTransfer<T>) {
    return ::new (storage) T(TransferSource(staged));
}

template <typename Arg>
[[nodiscard]] inline bool PointsInsideStorage(const void* storage, size_t storageBytes, const Arg& arg) noexcept {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(__builtin_addressof(arg));
    const uintptr_t begin = reinterpret_cast<uintptr_t>(storage);
    return addr >= begin && addr < begin + storageBytes;
}

} // namespace detail

// Optional<T> (kernel.md §2.1): explicit empty state, only the active value is
// constructed and destroyed. Empty is distinct from a stored zero value.
template <typename T>
class Optional {
    struct InPlaceTag {};

public:
    Optional() noexcept = default;
    explicit Optional(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>)
        requires std::is_copy_constructible_v<T>
        : m_hasValue(false) {
        ::new (static_cast<void*>(__builtin_addressof(m_storage.value))) T(value);
        m_hasValue = true;
    }
    explicit Optional(T&& value) noexcept(detail::kNothrowTransfer<T>)
        requires(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
        : m_hasValue(false) {
        detail::ConstructStaged(static_cast<void*>(__builtin_addressof(m_storage.value)), value);
        m_hasValue = true;
    }
    Optional(const Optional& other) noexcept(std::is_nothrow_copy_constructible_v<T>)
        requires std::is_copy_constructible_v<T>
        : m_hasValue(false) {
        if (other.m_hasValue) {
            ::new (static_cast<void*>(__builtin_addressof(m_storage.value))) T(*other.TryGet());
            m_hasValue = true;
        }
    }
    Optional(Optional&& other) noexcept(detail::kNothrowTransfer<T>)
        requires(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
        : m_hasValue(false) {
        if (other.m_hasValue) {
            detail::ConstructStaged(static_cast<void*>(__builtin_addressof(m_storage.value)), *other.TryGet());
            m_hasValue = true;
            other.Reset();
        }
    }
    Optional& operator=(const Optional& other) noexcept(
        std::is_nothrow_copy_constructible_v<T> && detail::kNothrowTransfer<T>)
        requires std::is_copy_constructible_v<T>
    {
        if (this != &other) {
            if (other.m_hasValue) {
                // Stage copy before Reset() to prevent self-nested assignment UAF.
                T copy(*other.TryGet());
                Reset();
                detail::ConstructStaged(static_cast<void*>(__builtin_addressof(m_storage.value)), copy);
                m_hasValue = true;
            } else {
                Reset();
            }
        }
        return *this;
    }
    Optional& operator=(Optional&& other) noexcept(detail::kNothrowTransfer<T>)
        requires(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
    {
        if (this != &other) {
            if (other.m_hasValue) {
                // Move and reset source before destroying *this so a nested other is still alive.
                T moved(detail::TransferSource(*other.TryGet()));
                other.Reset();
                Reset();
                detail::ConstructStaged(static_cast<void*>(__builtin_addressof(m_storage.value)), moved);
                m_hasValue = true;
            } else {
                Reset();
            }
        }
        return *this;
    }
    ~Optional() { Reset(); }

    // Prvalue factory so even an immovable T is constructed directly in place.
    template <typename... Args>
    [[nodiscard]] static Optional Make(Args&&... args) {
        return Optional(InPlaceTag{}, std::forward<Args>(args)...);
    }

    [[nodiscard]] bool HasValue() const noexcept { return m_hasValue; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_hasValue; }

    [[nodiscard]] T* TryGet() noexcept { return m_hasValue ? std::launder(__builtin_addressof(m_storage.value)) : nullptr; }
    [[nodiscard]] const T* TryGet() const noexcept {
        return m_hasValue ? std::launder(__builtin_addressof(m_storage.value)) : nullptr;
    }
    [[nodiscard]] T& Value() noexcept {
        assert(m_hasValue && "Optional::Value() called when Optional is empty");
        return *std::launder(__builtin_addressof(m_storage.value));
    }
    [[nodiscard]] const T& Value() const noexcept {
        assert(m_hasValue && "Optional::Value() called when Optional is empty");
        return *std::launder(__builtin_addressof(m_storage.value));
    }
    [[nodiscard]] T& operator*() noexcept { return Value(); }
    [[nodiscard]] const T& operator*() const noexcept { return Value(); }

    void Reset() noexcept {
        if (m_hasValue) {
            m_hasValue = false;
            std::launder(__builtin_addressof(m_storage.value))->~T();
        }
    }

    // For movable or copyable T, Emplace stages the replacement before Reset() so arguments
    // may safely reference the old value. For immovable T, replacement must be built in place:
    // callers MUST ensure all arguments remain valid after Reset() destroys the active value.
    template <typename... Args>
    T& Emplace(Args&&... args) {
        if (m_hasValue) {
            if constexpr (std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>) {
                T staged(std::forward<Args>(args)...);
                Reset();
                T* object = detail::ConstructStaged(static_cast<void*>(__builtin_addressof(m_storage.value)), staged);
                m_hasValue = true;
                return *object;
            } else {
                assert((!detail::PointsInsideStorage(&m_storage, sizeof(m_storage), args) && ...) &&
                       "Immovable Optional::Emplace argument aliases active storage");
                Reset();
            }
        }
        T* object = ::new (static_cast<void*>(__builtin_addressof(m_storage.value))) T(std::forward<Args>(args)...);
        m_hasValue = true;
        return *object;
    }

private:
    template <typename... Args>
    explicit Optional(InPlaceTag, Args&&... args) : m_hasValue(false) {
        ::new (static_cast<void*>(__builtin_addressof(m_storage.value))) T(std::forward<Args>(args)...);
        m_hasValue = true;
    }

    union Storage {
        unsigned char empty;
        T value;

        constexpr Storage() noexcept : empty(0) {}
        ~Storage() noexcept {}
    };

    Storage m_storage{};
    bool m_hasValue = false;
};

namespace detail {

template <typename... Ts>
struct TypeList {};

template <size_t Index, typename List>
struct ListAt;

template <typename T, typename... Rest>
struct ListAt<0, TypeList<T, Rest...>> {
    using Type = T;
};

template <size_t Index, typename T, typename... Rest>
struct ListAt<Index, TypeList<T, Rest...>> {
    using Type = typename ListAt<Index - 1, TypeList<Rest...>>::Type;
};

template <typename... Ts>
struct ChoiceStorage;

template <typename T>
struct ChoiceStorage<T> {
    static constexpr size_t kSize = sizeof(T);
    static constexpr size_t kAlign = alignof(T);
};

template <typename T, typename... Rest>
struct ChoiceStorage<T, Rest...> {
    static constexpr size_t kSize = sizeof(T) > ChoiceStorage<Rest...>::kSize ? sizeof(T)
                                                                               : ChoiceStorage<Rest...>::kSize;
    static constexpr size_t kAlign = alignof(T) > ChoiceStorage<Rest...>::kAlign ? alignof(T)
                                                                                  : ChoiceStorage<Rest...>::kAlign;
};

} // namespace detail

// Choice<Ts...> (kernel.md §2.1): tagged union that records the active branch
// explicitly and constructs/destroys only that alternative.
template <typename... Ts>
class Choice {
    static_assert(sizeof...(Ts) > 0, "Choice requires at least one alternative");

public:
    using Types = detail::TypeList<Ts...>;
    static constexpr size_t kEmptyIndex = static_cast<size_t>(-1);

    Choice() noexcept = default;
    Choice(const Choice& other) noexcept((std::is_nothrow_copy_constructible_v<Ts> && ...))
        requires(std::is_copy_constructible_v<Ts> && ...)
    {
        CopyFrom(other);
    }
    Choice(Choice&& other) noexcept((detail::kNothrowTransfer<Ts> && ...))
        requires((std::is_move_constructible_v<Ts> || std::is_copy_constructible_v<Ts>) && ...)
    {
        MoveFrom(other);
    }
    Choice& operator=(const Choice& other) noexcept(
        ((std::is_nothrow_copy_constructible_v<Ts> && detail::kNothrowTransfer<Ts>) && ...))
        requires(std::is_copy_constructible_v<Ts> && ...)
    {
        if (this != &other) {
            Choice staged(other);
            Reset();
            MoveFrom(staged);
        }
        return *this;
    }
    Choice& operator=(Choice&& other) noexcept((detail::kNothrowTransfer<Ts> && ...))
        requires((std::is_move_constructible_v<Ts> || std::is_copy_constructible_v<Ts>) && ...)
    {
        if (this != &other) {
            Choice staged(std::move(other));
            Reset();
            MoveFrom(staged);
        }
        return *this;
    }
    ~Choice() { Reset(); }

    template <size_t Index, typename... Args>
    [[nodiscard]] static Choice Make(Args&&... args) {
        return Choice(std::integral_constant<size_t, Index>{}, std::forward<Args>(args)...);
    }

    // For movable or copyable Alternative, Emplace stages the replacement before Reset().
    // For immovable Alternative, replacement is built in place: callers MUST ensure all
    // arguments survive Reset() and do not alias storage inside *this.
    template <size_t Index, typename... Args>
    typename detail::ListAt<Index, Types>::Type& Emplace(Args&&... args) {
        static_assert(Index < sizeof...(Ts), "Choice index out of range");
        using Alternative = typename detail::ListAt<Index, Types>::Type;
        if (m_index != kEmptyIndex) {
            if constexpr (std::is_move_constructible_v<Alternative> || std::is_copy_constructible_v<Alternative>) {
                Alternative staged(std::forward<Args>(args)...);
                Reset();
                Alternative* object = detail::ConstructStaged(static_cast<void*>(m_storage), staged);
                m_index = Index;
                return *object;
            } else {
                assert((!detail::PointsInsideStorage(m_storage, sizeof(m_storage), args) && ...) &&
                       "Immovable Choice::Emplace argument aliases active storage");
                Reset();
            }
        }
        Alternative* object = ::new (static_cast<void*>(m_storage)) Alternative(std::forward<Args>(args)...);
        m_index = Index;
        return *object;
    }

    [[nodiscard]] size_t Index() const noexcept { return m_index; }
    [[nodiscard]] bool HasValue() const noexcept { return m_index != kEmptyIndex; }

    template <size_t Index>
    [[nodiscard]] typename detail::ListAt<Index, Types>::Type* TryGet() noexcept {
        if (m_index != Index) {
            return nullptr;
        }
        return std::launder(reinterpret_cast<typename detail::ListAt<Index, Types>::Type*>(m_storage));
    }

    template <size_t Index>
    [[nodiscard]] const typename detail::ListAt<Index, Types>::Type* TryGet() const noexcept {
        if (m_index != Index) {
            return nullptr;
        }
        return std::launder(reinterpret_cast<const typename detail::ListAt<Index, Types>::Type*>(m_storage));
    }

    void Reset() noexcept {
        if (m_index != kEmptyIndex) {
            const size_t activeIndex = m_index;
            m_index = kEmptyIndex;
            DestroyAt<0>(activeIndex, m_storage);
        }
    }

private:
    // Return a prvalue from Make so even an immovable alternative is constructed in place.
    template <size_t Index, typename... Args>
    explicit Choice(std::integral_constant<size_t, Index>, Args&&... args) {
        Emplace<Index>(std::forward<Args>(args)...);
    }

    template <size_t Index = 0>
    static void DestroyAt(size_t activeIndex, void* storage) noexcept {
        if constexpr (Index < sizeof...(Ts)) {
            if (activeIndex == Index) {
                using Alternative = typename detail::ListAt<Index, Types>::Type;
                std::launder(reinterpret_cast<Alternative*>(storage))->~Alternative();
            } else {
                DestroyAt<Index + 1>(activeIndex, storage);
            }
        }
    }

    template <size_t Index = 0>
    static void CopyAt(size_t activeIndex, void* destination, const void* source) {
        if constexpr (Index < sizeof...(Ts)) {
            if (activeIndex == Index) {
                using Alternative = typename detail::ListAt<Index, Types>::Type;
                const Alternative* from = std::launder(reinterpret_cast<const Alternative*>(source));
                ::new (destination) Alternative(*from);
            } else {
                CopyAt<Index + 1>(activeIndex, destination, source);
            }
        }
    }

    template <size_t Index = 0>
    static void MoveAt(size_t activeIndex, void* destination, void* source) {
        if constexpr (Index < sizeof...(Ts)) {
            if (activeIndex == Index) {
                using Alternative = typename detail::ListAt<Index, Types>::Type;
                Alternative* from = std::launder(reinterpret_cast<Alternative*>(source));
                detail::ConstructStaged(destination, *from);
            } else {
                MoveAt<Index + 1>(activeIndex, destination, source);
            }
        }
    }

    void CopyFrom(const Choice& other) {
        if (other.m_index != kEmptyIndex) {
            CopyAt<0>(other.m_index, m_storage, other.m_storage);
            m_index = other.m_index;
        }
    }

    void MoveFrom(Choice& other) {
        if (other.m_index != kEmptyIndex) {
            MoveAt<0>(other.m_index, m_storage, other.m_storage);
            m_index = other.m_index;
            other.Reset();
        }
    }

    alignas(detail::ChoiceStorage<Ts...>::kAlign) unsigned char m_storage[detail::ChoiceStorage<Ts...>::kSize];
    size_t m_index = kEmptyIndex;
};

} // namespace nova
