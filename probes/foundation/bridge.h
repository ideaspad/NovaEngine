#ifndef NOVA_PROBE_FOUNDATION_BRIDGE_H
#define NOVA_PROBE_FOUNDATION_BRIDGE_H

/* Public C99/C++20 bridge declaration for TEST-001-09.
   Zero STL containers/strings and zero vendor RmlUi leakage (ADR-0012). */

#include <stddef.h>
#include <stdint.h>

#if defined(_LIBCPP_VECTOR) || defined(_LIBCPP_STRING) || defined(_LIBCPP_STRING_VIEW) || defined(_LIBCPP_SPAN) || \
    defined(_LIBCPP_MAP) || defined(_LIBCPP_UNORDERED_MAP) || defined(_LIBCPP_DEQUE) || defined(_LIBCPP_LIST) ||   \
    defined(_LIBCPP_SET) || defined(_LIBCPP_IOSTREAM) || defined(_GLIBCXX_VECTOR) || defined(_GLIBCXX_STRING) ||   \
    defined(_GLIBCXX_STRING_VIEW) || defined(_GLIBCXX_SPAN) || defined(_GLIBCXX_MAP) ||                            \
    defined(_GLIBCXX_UNORDERED_MAP) || defined(_GLIBCXX_DEQUE) || defined(_GLIBCXX_LIST) ||                        \
    defined(_GLIBCXX_SET) || defined(_GLIBCXX_IOSTREAM) || defined(_VECTOR_) || defined(_STRING_) ||               \
    defined(_STRING_VIEW_) || defined(_SPAN_) || defined(_MAP_) || defined(_UNORDERED_MAP_) || defined(_DEQUE_) || \
    defined(_LIST_) || defined(_SET_) || defined(_IOSTREAM_)
#error "bridge.h must not pull in STL container or string headers (ADR-0012)"
#endif

#if defined(RMLUI_CORE_SPAN_H) || defined(RMLUI_CORE_DEBUG_H) || defined(RMLUI_CORE_HEADER_H) || \
    defined(RMLUI_CONFIG_CONFIG_H)
#error "bridge.h must not pull in vendor RmlUi headers (ADR-0012)"
#endif

#define NOVA_PROBE_LAST_MAX_COUNT UINT32_C(5)
#define NOVA_PROBE_STATUS_OK INT32_C(0)
#define NOVA_PROBE_STATUS_INVALID INT32_C(-1)

#ifdef __cplusplus
static_assert(sizeof(uint32_t) == 4u, "uint32_t ABI width must be 4 bytes");
static_assert(sizeof(int32_t) == 4u, "int32_t ABI width must be 4 bytes");
static_assert(alignof(uint32_t) >= 1u && (alignof(uint32_t) & (alignof(uint32_t) - 1u)) == 0u &&
                  alignof(uint32_t) <= sizeof(uint32_t),
              "uint32_t alignment must be a power of two within element size");
static_assert(NOVA_PROBE_LAST_MAX_COUNT > 0u && NOVA_PROBE_LAST_MAX_COUNT <= SIZE_MAX / sizeof(uint32_t),
              "NOVA_PROBE_LAST_MAX_COUNT must be non-zero and fit in size_t byte span");
static_assert(NOVA_PROBE_STATUS_OK == 0 && NOVA_PROBE_STATUS_INVALID < 0,
              "Bridge status codes must keep 0=OK and <0=error");

#define NOVA_PROBE_BRIDGE_NOEXCEPT noexcept
#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(nodiscard)
#define NOVA_PROBE_BRIDGE_NODISCARD [[nodiscard]]
#endif
#endif
#else
typedef struct nova_probe_bridge_u32_align_probe_ {
    char pad;
    uint32_t value;
} nova_probe_bridge_u32_align_probe_;

#define NOVA_PROBE_BRIDGE_ALIGNOF_U32 offsetof(nova_probe_bridge_u32_align_probe_, value)
#define NOVA_PROBE_BRIDGE_SA(cond, label) typedef char nova_probe_bridge_sa_##label[(cond) ? 1 : -1]

NOVA_PROBE_BRIDGE_SA(sizeof(uint32_t) == 4u, u32_size);
NOVA_PROBE_BRIDGE_SA(sizeof(int32_t) == 4u, i32_size);
NOVA_PROBE_BRIDGE_SA(NOVA_PROBE_BRIDGE_ALIGNOF_U32 >= 1u &&
                         (NOVA_PROBE_BRIDGE_ALIGNOF_U32 & (NOVA_PROBE_BRIDGE_ALIGNOF_U32 - 1u)) == 0u &&
                         NOVA_PROBE_BRIDGE_ALIGNOF_U32 <= sizeof(uint32_t),
                     u32_align);
NOVA_PROBE_BRIDGE_SA(NOVA_PROBE_LAST_MAX_COUNT > 0u && NOVA_PROBE_LAST_MAX_COUNT <= SIZE_MAX / sizeof(uint32_t),
                     max_count_bounds);
NOVA_PROBE_BRIDGE_SA(NOVA_PROBE_STATUS_OK == 0 && NOVA_PROBE_STATUS_INVALID < 0, status_codes);

#undef NOVA_PROBE_BRIDGE_SA
#undef NOVA_PROBE_BRIDGE_ALIGNOF_U32
#define NOVA_PROBE_BRIDGE_NOEXCEPT
#endif

#ifndef NOVA_PROBE_BRIDGE_NODISCARD
#define NOVA_PROBE_BRIDGE_NODISCARD
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Values are borrowed only for the call. Both pointers must be non-null and
   properly aligned for uint32_t, and 1 <= count <= NOVA_PROBE_LAST_MAX_COUNT.
   Failure leaves *output untouched. */
NOVA_PROBE_BRIDGE_NODISCARD int32_t nova_probe_last(
    const uint32_t* values, uint32_t count, uint32_t* output) NOVA_PROBE_BRIDGE_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef NOVA_PROBE_BRIDGE_NODISCARD
#undef NOVA_PROBE_BRIDGE_NOEXCEPT

#endif /* NOVA_PROBE_FOUNDATION_BRIDGE_H */
