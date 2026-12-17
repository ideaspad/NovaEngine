#include "bridge.h"

#include <RmlUi/Core/Debug.h>
#include <RmlUi/Core/Span.h>

extern "C" int32_t nova_probe_last(const uint32_t* values, uint32_t count, uint32_t* output) noexcept {
    if (!values || !output || count == 0 || count > 5) {
        return -1;
    }
    const Rml::Span<const uint32_t> items(values, count);
    *output = items[items.size() - 1];
    return 0;
}
