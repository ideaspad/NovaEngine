#include <stdio.h>

#include "compute/compute_protocol.hpp"
#include "compute/compute_reflection.hpp"
#include "compute/compute_types.hpp"
#include "core/compute_dispatch.hpp"

int main() {
    const nova::rhi::u64 digest = nova::rhi::compute::ComputeCommandProtocolDigest();
    const bool ok = (digest != 0u) && (sizeof(nova::rhi::compute::DrawIndexedIndirectArgs) == 20u) &&
                    (sizeof(nova::render::ComputeCompletionPayload) == 64u);
    printf("P18 purity probe digest=0x%016llx ok=%d\n", static_cast<unsigned long long>(digest), ok ? 1 : 0);
    return ok ? 0 : 1;
}
