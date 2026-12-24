#include "bridge.h"

#include <stddef.h>
#include <stdint.h>

#include <RmlUi/Core/Debug.h>
#include <RmlUi/Core/Span.h>

namespace {

static_assert(NOVA_PROBE_LAST_MAX_COUNT == 5u, "Bridge probe max count must remain 5");
static_assert(NOVA_PROBE_LAST_MAX_COUNT <= SIZE_MAX / sizeof(uint32_t),
              "Bridge probe byte span must fit in size_t");
static_assert(alignof(uint32_t) >= 1u && (alignof(uint32_t) & (alignof(uint32_t) - 1u)) == 0u,
              "uint32_t alignment must be a power of two");

[[nodiscard]] bool IsAlignedU32(const void* ptr) noexcept {
    return (reinterpret_cast<uintptr_t>(ptr) & static_cast<uintptr_t>(alignof(uint32_t) - 1u)) == 0u;
}

[[nodiscard]] bool IsValidByteSpan(const void* ptr, size_t byteSpan) noexcept {
    if (ptr == nullptr || byteSpan == 0u) {
        return false;
    }
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    return static_cast<uintptr_t>(UINTPTR_MAX) - addr >= static_cast<uintptr_t>(byteSpan - 1u);
}

} // namespace

extern "C" int32_t nova_probe_last(const uint32_t* values, uint32_t count, uint32_t* output) noexcept {
    if (values == nullptr || output == nullptr || count == 0u || count > NOVA_PROBE_LAST_MAX_COUNT) {
        return NOVA_PROBE_STATUS_INVALID;
    }
    if (!IsAlignedU32(values) || !IsAlignedU32(output)) {
        return NOVA_PROBE_STATUS_INVALID;
    }
    const size_t itemCount = static_cast<size_t>(count);
    const size_t byteSpan = itemCount * sizeof(uint32_t);
    if (!IsValidByteSpan(values, byteSpan) || !IsValidByteSpan(output, sizeof(uint32_t))) {
        return NOVA_PROBE_STATUS_INVALID;
    }
    const Rml::Span<const uint32_t> items(values, itemCount);
    if (items.empty() || items.data() != values || items.size() != itemCount) {
        return NOVA_PROBE_STATUS_INVALID;
    }
    const uint32_t lastValue = items[items.size() - 1u];
    *output = lastValue;
    return NOVA_PROBE_STATUS_OK;
}
