#include "vfx.hpp"

#include <stdio.h>

#include "backends/null/null_device.hpp"

int main() {
    using namespace nova;
    using namespace nova::vfx;

    HeapAllocator heap;
    {
        const rhi::DeviceCaps nullCaps = rhi::NullDevice::NullCaps();

        // Verify capability gate on Tier 0/Null caps (Compute=0, StorageBuffer=0).
        const SimCapabilityReport gpuCheck = EvaluateSimCapability(nullCaps, SimMode::ForceGpu);
        if (gpuCheck.supported || gpuCheck.diagnostic != CapabilityDiagnosticCode::UnsupportedCapability) {
            return 1;
        }

        EmitterDesc desc;
        desc.simulation.maxParticles = 32u;
        desc.simulation.simMode = SimMode::CpuOnly;
        desc.simulation.seed = UINT64_C(0x123456789ABCDEF0);
        desc.attributeMask = Attr_Position | Attr_Velocity | Attr_Age | Attr_Lifetime | Attr_Color;
        desc.spawnRate = 60.0f;
        desc.lifetimeMin = 0.5f;
        desc.lifetimeMax = 1.0f;
        desc.gravity = Vec3(0.0f, 98.0f, 0.0f);

        const Result<CompiledEmitter> compiled = CompileEmitter(desc);
        if (compiled.IsErr()) {
            return 2;
        }

        VfxSystem vfx;
        if (vfx.Initialize(heap.Context(), nullCaps, 8u).IsErr()) {
            return 3;
        }
        vfx.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> handle = vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
        if (handle.IsErr()) {
            return 4;
        }
        if (vfx.StepFixed(5u, 1.0f / 60.0f).IsErr()) {
            return 5;
        }
        const ParticleBufferSoA* buf = vfx.TryGetParticleBuffer(handle.Value(), 0u);
        if (buf == nullptr || buf->aliveCount == 0u || buf->sizes.Capacity() != 0u || buf->rotations.Capacity() != 0u) {
            return 6;
        }
        vfx.Shutdown();
    }

    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u ||
        heap.CrossContextDeallocationCount() != 0u) {
        return 7;
    }

    puts("NOVA_VFX_PURITY ok");
    return 0;
}
