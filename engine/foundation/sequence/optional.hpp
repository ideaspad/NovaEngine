#pragma once

#include <stddef.h>
#include <new>
#include <type_traits>
#include <utility>

namespace nova {

// Optional<T> (kernel.md §2.1): explicit empty state, only the active value is
// constructed and destroyed. Empty is distinct from a stored zero value.
template <typename T>
class Optional {
public:
    Optional() noexcept = default;
    explicit Optional(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) : m_hasValue(true) {
        ::new (static_cast<void*>(m_storage)) T(value);
    }
    explicit Optional(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>) : m_hasValue(true) {
        ::new (static_cast<void*>(m_storage)) T(std::move(value));
    }
    Optional(const Optional& other) : m_hasValue(other.m_hasValue) {
        if (m_hasValue) {
            ::new (static_cast<void*>(m_storage)) T(*other.TryGet());
        }
    }
    Optional(Optional&& other) noexcept(std::is_nothrow_move_constructible_v<T>) : m_hasValue(other.m_hasValue) {
        if (m_hasValue) {
            ::new (static_cast<void*>(m_storage)) T(std::move(*other.TryGet()));
            other.Reset();
        }
    }
    Optional& operator=(const Optional& other) {
        if (this != &other) {
            Reset();
            if (other.m_hasValue) {
                ::new (static_cast<void*>(m_storage)) T(*other.TryGet());
                m_hasValue = true;
            }
        }
        return *this;
    }
    Optional& operator=(Optional&& other) {
        if (this != &other) {
            Reset();
            if (other.m_hasValue) {
                ::new (static_cast<void*>(m_storage)) T(std::move(*other.TryGet()));
                m_hasValue = true;
                other.Reset();
            }
        }
        return *this;
    }
    ~Optional() { Reset(); }

    [[nodiscard]] bool HasValue() const noexcept { return m_hasValue; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_hasValue; }

    [[nodiscard]] T* TryGet() noexcept { return m_hasValue ? reinterpret_cast<T*>(m_storage) : nullptr; }
    [[nodiscard]] const T* TryGet() const noexcept {
        return m_hasValue ? reinterpret_cast<const T*>(m_storage) : nullptr;
    }
    [[nodiscard]] T& Value() noexcept { return *reinterpret_cast<T*>(m_storage); }
    [[nodiscard]] const T& Value() const noexcept { return *reinterpret_cast<const T*>(m_storage); }
    [[nodiscard]] T& operator*() noexcept { return Value(); }
    [[nodiscard]] const T& operator*() const noexcept { return Value(); }

    void Reset() noexcept {
        if (m_hasValue) {
            reinterpret_cast<T*>(m_storage)->~T();
            m_hasValue = false;
        }
    }

    template <typename... Args>
    T& Emplace(Args&&... args) {
        Reset();
        T* object = ::new (static_cast<void*>(m_storage)) T(std::forward<Args>(args)...);
        m_hasValue = true;
        return *object;
    }

private:
    alignas(T) unsigned char m_storage[sizeof(T)]{};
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
    Choice(const Choice& other) { CopyFrom(other); }
    Choice(Choice&& other) noexcept { MoveFrom(other); }
    Choice& operator=(const Choice& other) {
        if (this != &other) {
            Reset();
            CopyFrom(other);
        }
        return *this;
    }
    Choice& operator=(Choice&& other) noexcept {
        if (this != &other) {
            Reset();
            MoveFrom(other);
        }
        return *this;
    }
    ~Choice() { Reset(); }

    template <size_t Index, typename... Args>
    [[nodiscard]] static Choice Make(Args&&... args) {
        Choice result;
        result.Emplace<Index>(std::forward<Args>(args)...);
        return result;
    }

    template <size_t Index, typename... Args>
    typename detail::ListAt<Index, Types>::Type& Emplace(Args&&... args) {
        static_assert(Index < sizeof...(Ts), "Choice index out of range");
        Reset();
        using Alternative = typename detail::ListAt<Index, Types>::Type;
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
            DestroyAt<0>(m_index, m_storage);
            m_index = kEmptyIndex;
        }
    }

private:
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
                ::new (destination) Alternative(std::move(*from));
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

    alignas(detail::ChoiceStorage<Ts...>::kAlign) unsigned char m_storage[detail::ChoiceStorage<Ts...>::kSize]{};
    size_t m_index = kEmptyIndex;
};

} // namespace nova
