#pragma once

#include <string.h>

#include "sequence/array.hpp"
#include "text/string_view.hpp"

namespace nova::shader::detail {

inline int CompareKey(StringView a, StringView b) noexcept {
    const size_t n = a.Size() < b.Size() ? a.Size() : b.Size();
    const int order = n ? memcmp(a.Data(), b.Data(), n) : 0;
    return order ? order : (a.Size() > b.Size()) - (a.Size() < b.Size());
}

// In-place heapsort for trivial index records. No recursion or scratch allocation.
template <class T, class Less>
void SortIndex(Array<T>& rows, Less less) noexcept {
    T* data = rows.Data();
    const auto sift = [&](size_t root, size_t end) noexcept {
        const T value = data[root];
        while (root < end / 2u) {
            size_t child = root * 2u + 1u;
            if (child + 1u < end && less(data[child], data[child + 1u])) {
                ++child;
            }
            if (!less(value, data[child])) {
                break;
            }
            data[root] = data[child];
            root = child;
        }
        data[root] = value;
    };
    for (size_t i = rows.Size() / 2u; i > 0; --i) {
        sift(i - 1u, rows.Size());
    }
    for (size_t end = rows.Size(); end > 1u; --end) {
        const T top = data[0];
        data[0] = data[end - 1u];
        data[end - 1u] = top;
        sift(0, end - 1u);
    }
}

template <class T, class Before>
size_t LowerBound(const Array<T>& rows, Before before) noexcept {
    size_t first = 0;
    size_t end = rows.Size();
    while (first < end) {
        const size_t mid = first + (end - first) / 2u;
        if (before(rows.Data()[mid])) {
            first = mid + 1u;
        } else {
            end = mid;
        }
    }
    return first;
}

} // namespace nova::shader::detail
