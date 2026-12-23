#pragma once

#include "runtime_app.hpp"
#include "vfx_canvas_output.hpp"
#include <stdio.h>

namespace nova::runtime2d::retry_test {

// The candidate reserves its specs, resolves fallback handles and finally
// allocates the complete binding table before resolving individual outputs.
// Intercept only that exact pair of allocations in these one-output fixtures.
struct BindingFailureAllocator final : IAllocator {
    explicit BindingFailureAllocator(AllocatorContext a) noexcept : parent(a) {}
    uint64_t InstanceId() const noexcept override { return id; }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (armed) {
            const size_t entries = static_cast<size_t>(count) * vfx::kMaxOutputsPerEmitter;
            if (bytes == (entries < 4u ? 4u : entries) * sizeof(VfxOutputBindingSpec) &&
                alignment == alignof(VfxOutputBindingSpec)) {
                specsSeen = true;
            } else if (specsSeen && bytes == count * sizeof(VfxOutputBindingOverride) &&
                       alignment == alignof(VfxOutputBindingOverride)) {
                armed = false;
                ++denied;
                return nullptr;
            }
        }
        return parent.AllocateRaw(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return parent.DeallocateRaw(ptr, bytes, alignment);
    }
    AllocatorContext parent{};
    const uint64_t id = NextAllocatorInstanceId();
    bool armed = false;
    bool specsSeen = false;
    uint32_t count = 0;
    uint32_t denied = 0;
};

#define VFX_RETRY_CHECK(x) do { if (!(x)) { \
    printf("VFX_RETRY_FAIL line=%d %s\n", __LINE__, #x); return false; \
} } while (false)

template <typename Draw>
bool CheckBindingRetry(Runtime2DApp& app, BindingFailureAllocator& fault, StringView effect,
                       uint32_t emitters, uint32_t particles, Draw&& draw) noexcept {
    VFX_RETRY_CHECK(emitters >= 2u && emitters <= 3u);
    for (unsigned mode = 0u; mode != 4u; ++mode) {
        const bool world = (mode & 1u) != 0u;
        const bool oom = mode >= 2u;
        VFX_RETRY_CHECK(draw(mode, 0u));
        const auto key = app.ActiveWorldKey();
        const auto state = app.ComputeWorldStateHash();
        const auto snapshot = app.Snapshot();
        const auto asset = app.ActiveVfxEmitterHash();
        const auto generation = app.LastVfxRenderStats().activeDeviceGeneration;
        VFX_RETRY_CHECK(snapshot.vfxAliveParticles == particles && snapshot.vfxStepCount > 0u);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().particlesTraversed == particles);
        rhi::TextureHandle live[3]{};
        for (uint32_t i = 0; i < emitters; ++i) {
            live[i] = app.InspectVfxOutputTexture(i, 0u);
            VFX_RETRY_CHECK(live[i].IsValid());
        }
        const auto attempt = [&]() noexcept {
            return world ? app.Restart() : app.LoadVfxEffectJson(effect, 0u);
        };
        fault.count = emitters;
        fault.specsSeen = false;
        fault.denied = 0;
        fault.armed = oom;
        if (!oom) app.SetVfxRebuildFaultForTest(true);
        const auto failed = attempt();
        fault.armed = false;
        VFX_RETRY_CHECK(failed.Code() == (oom ? ErrorCode::OutOfMemory : ErrorCode::InternalError));
        VFX_RETRY_CHECK(fault.denied == (oom ? 1u : 0u));
        VFX_RETRY_CHECK(failed.GetError().position == (oom ? 8u : 68u));
        VFX_RETRY_CHECK(failed.GetError().message == StringView(oom ? "failed to reserve staged VFX output bindings"
                                                                   : "injected VFX final pipeline rebuild failure"));
        VFX_RETRY_CHECK(!app.IsWorldQuarantined() && app.ActiveWorldKey() == key);
        VFX_RETRY_CHECK(state == app.ComputeWorldStateHash() && app.ActiveVfxEmitterHash() == asset);
        VFX_RETRY_CHECK(app.Snapshot().vfxStepCount == snapshot.vfxStepCount);
        VFX_RETRY_CHECK(app.Snapshot().vfxAliveParticles == snapshot.vfxAliveParticles);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().activeDeviceGeneration == generation);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().bindingCount == emitters);
        for (uint32_t i = 0; i < emitters; ++i) {
            VFX_RETRY_CHECK(app.InspectVfxOutputTexture(i, 0u) == live[i]);
        }
        VFX_RETRY_CHECK(draw(mode, 1u));
        VFX_RETRY_CHECK(app.LastVfxRenderStats().particlesTraversed == particles);
        VFX_RETRY_CHECK(app.Snapshot().vfxStepCount == snapshot.vfxStepCount);
        VFX_RETRY_CHECK(attempt().IsOk());
        const auto next = app.ActiveWorldKey();
        VFX_RETRY_CHECK((next != key) == world);
        VFX_RETRY_CHECK(app.ActiveVfxEmitterHash() == asset && app.Snapshot().vfxStepCount == 0u);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().activeDeviceGeneration == generation + 1u);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().bindingCount == emitters);
        for (uint32_t i = 0; i < emitters; ++i) {
            VFX_RETRY_CHECK(app.InspectVfxOutputTexture(i, 0u) == live[i]);
        }
        VFX_RETRY_CHECK(app.StepFixedTicks(1u).IsOk());
        VFX_RETRY_CHECK(draw(mode, 2u));
        VFX_RETRY_CHECK(app.ActiveWorldKey() == next && app.Snapshot().vfxStepCount == 1u);
        VFX_RETRY_CHECK(app.Snapshot().vfxAliveParticles == particles);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().activeDeviceGeneration == generation + 1u);
        VFX_RETRY_CHECK(app.LastVfxRenderStats().particlesTraversed == particles);
        printf("VFX_RETRY world=%u oom=%u generation=%llu->%llu particles=%u step=1\n",
               world ? 1u : 0u, oom ? 1u : 0u, static_cast<unsigned long long>(generation),
               static_cast<unsigned long long>(generation + 1u), particles);
    }
    return true;
}
#undef VFX_RETRY_CHECK

} // namespace nova::runtime2d::retry_test
