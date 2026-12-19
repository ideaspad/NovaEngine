#include "data/nef1_format.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_plan.hpp"

#include <stdio.h>

#include "memory/allocator.hpp"

int main() {
    using namespace nova;
    using namespace nova::vfx;

    // Verify pure runtime linkage (nova_vfx_cpu + nova_vfx_plan + nova_foundation + nova_rhi ONLY).
    // Must NOT reference or link any host JSON parser or NEF1 compiler symbols.
    const uint32_t rngWords[7] = {1u, 0u, 7u, 0u, 0u, 0u, 1u};
    const uint32_t rngOut = VfxChannelRngWords(rngWords);
    if (rngOut != 0x937b451du) {
        fprintf(stderr, "purity probe RNG mismatch: 0x%08x\n", rngOut);
        return 1;
    }

    HeapAllocator heap;
    const uint8_t bogus[8] = {'B', 'A', 'D', '!', 0, 0, 0, 0};
    Nef1Diagnostic diag{};
    Result<Nef1Plan> r = ValidateAndReadNef1Envelope(Span<const uint8_t>(bogus, 8u), heap.Context(), nullptr, &diag);
    if (r.IsOk() || diag.stage != Nef1DiagStage::Envelope) {
        fprintf(stderr, "purity probe expected envelope rejection\n");
        return 2;
    }

    printf("nova_p12_runtime_purity_probe PASS (rng=0x%08x)\n", rngOut);
    return 0;
}
