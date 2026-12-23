#include "live_vfx.hpp"
#ifdef NOVA_CHECK_BURST_PROGRAM
#include "live_vfx_program.hpp"
#endif

#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::rhi;

struct Recorder {
    uint32_t resources = 0;
    uint32_t failAt = 0;
    uint32_t creates = 0;
    uint32_t draws = 0;
    bool refuseRelease = false;
    bool refuseBuffers = false;
    bool written = false;
    bool failDraw = false;
    bool indirect = false;
    ios_host::BurstParameters params{};

    template <class Tag>
    Result<Handle<Tag>> Create() {
        if (++creates == failAt) return Error{ErrorCode::OutOfMemory, "test", "injected"};
        ++resources;
        return MakeHandle<Tag>(1, creates, 1);
    }

    Result<TextureHandle> CreateTexture(const TextureDesc& desc) {
        if (desc.extent.width != 64 || desc.extent.height != 64 ||
            !HasUsage(desc.usage, TextureUsage::Sampled) || !HasUsage(desc.usage, TextureUsage::ColorAttachment)) {
            return Error{ErrorCode::InvalidArgument, "test", "texture"};
        }
        return Create<TextureTag>();
    }
    Result<TextureViewHandle> CreateTextureView(TextureHandle, const TextureViewDesc&) {
        return Create<TextureViewTag>();
    }
    Result<BufferHandle> CreateBuffer(const BufferDesc& desc) {
        if (desc.size != 65 * 32 && desc.size != 20 && desc.size != 32 && desc.size != 255 * 32) {
            return Error{ErrorCode::InvalidArgument, "test", "size"};
        }
        if (desc.size == 20) indirect = HasUsage(desc.usage, BufferUsage::Indirect);
        return Create<BufferTag>();
    }
    bool RetireBuffer(BufferHandle) {
        if (refuseBuffers) return false;
        --resources;
        return true;
    }
    bool RetireOffscreenTexture(TextureHandle, TextureViewHandle view) {
        if (refuseRelease) return false;
        resources -= view ? 2u : 1u;
        return true;
    }
    Result<SubmissionToken> ExecuteComputeDraw(const metal::ComputeDraw& draw) {
        if (failDraw || draw.indirect != indirect || draw.constants.Size() != sizeof(params)) {
            return Error{ErrorCode::OutOfCapacity, "test", "rejected"};
        }
        memcpy(&params, draw.constants.Data(), sizeof(params));
        ++draws;
        return SubmissionToken{1, 1};
    }
    bool IsTextureSubresourceWritten(TextureHandle, uint32_t, uint32_t, TextureAspect) { return written; }
};

#define CHECK(expr) do { if (!(expr)) { printf("failed at %d: %s\n", __LINE__, #expr); return false; } } while (0)

bool Run(bool indirect) {
    HeapAllocator allocator;
    Recorder device;
    ios_host::BurstBackend<Recorder> adapter;
    const auto hooks = adapter.Bind(device, allocator.Context(), indirect);
    runtime2d::LiveVfxDispatch request{1, 2, 3, 4, 5, 6, 65, 120, 60, 64, 20, 0, 8, 10, 1, 3};
    auto prepare = [&]() { return hooks.prepare(hooks.context, request); };
    auto draw = [&]() { return hooks.dispatchDraw(hooks.context, request); };
    for (uint32_t step = 1; step <= 4; ++step) {
        device.creates = 0;
        device.failAt = step;
        CHECK(!prepare() && device.creates == step && device.resources == 0);
    }
    device.failAt = 0;
    CHECK(prepare() && device.resources == 4 && device.indirect == indirect);
    CHECK(!prepare() && device.resources == 4);
    ++request.deviceGeneration;
    CHECK(!draw() && !device.draws);
    --request.deviceGeneration;
    device.failDraw = true;
    CHECK(!draw() && !device.draws);
    device.failDraw = false;
    CHECK(!draw() && device.draws == 1);
    device.written = true;
    const auto result = draw();
    CHECK(result && result.Value().instanceId == 1 && result.Value().deviceGeneration == 5);
    CHECK(device.params.count == 65 && device.params.age == 4 && device.params.inverseSide == 1.0f / 64.0f);
    request.step = UINT64_MAX;
    const auto again = draw();
    CHECK(again && again.Value().texture == result.Value().texture && device.params.age == 120);
    hooks.retire(hooks.context, 1, 5);
    CHECK(device.resources == 4);
    device.refuseRelease = true;
    hooks.retire(hooks.context, 1, 6);
    CHECK(device.resources == 2 && !draw());
    device.refuseRelease = false;
    CHECK(prepare() && device.resources == 4);
    hooks.retire(hooks.context, 1, 6);
    CHECK(hooks.supportsTimedTrail);
    request.firstStep = 10;
    request.step = 2;
    CHECK(!prepare() && !device.resources);
    request.particleCount = 1;
    CHECK(prepare() && draw() && device.params.count == 1 && device.params.firstStep == 10 &&
          device.params.age == 2);
    hooks.retire(hooks.context, 1, 6);
    request.historyCapacity = 256;
    request.historyLifetimeSteps = 32;
    request.historyWidth = 3;
    request.keepTail = true;
    CHECK(!prepare() && !device.resources);
    request.historySpacing = 0.125f;
    request.firstStep = 4096 - 120 - 30;
    CHECK(!prepare() && !device.resources);
    --request.firstStep;
    request.historyCapacity++;
    CHECK(!prepare() && !device.resources);
    request.historyCapacity--;
    CHECK(prepare() && device.resources == 4);
    request.step = 4095;
    device.failDraw = true;
    CHECK(!draw());
    device.failDraw = false;
    CHECK(draw() && device.params.age == 4095 && device.params.capacity == 256 && device.params.count == 255 &&
          device.params.pointLife == 32 && device.params.spacing == 0.125f && device.params.keepTail == 1);
    request.step = 4000;
    CHECK(draw() && device.params.age == 4000);
    request.step = UINT64_MAX;
    CHECK(draw() && device.params.age == 4096);
    request.historyCapacity = 64;
    CHECK(!draw());
    device.refuseBuffers = true;
    CHECK(!adapter.Reset() && device.resources == 2 && !draw());
    Recorder other;
    CHECK(adapter.Bind(other, allocator.Context(), indirect).IsEmpty());
    CHECK(other.resources == 0 && device.resources == 2);
    device.refuseBuffers = false;
    CHECK(adapter.Reset() && adapter.Reset());
    CHECK(!prepare() && !draw() && device.resources == 0 && allocator.ActiveCount() == 0);
    request.historyCapacity = 256;
    const auto rebound = adapter.Bind(other, allocator.Context(), indirect);
    CHECK(rebound.IsBound() && rebound.prepare(rebound.context, request));
    other.refuseRelease = true;
    CHECK(!adapter.Reset() && other.resources == 2);
    other.resources = 0; // Simulate terminal device teardown after failed transfer.
    adapter.OnDeviceDestroyed();
    CHECK(adapter.Reset() && allocator.ActiveCount() == 0);
    return true;
}

#ifdef NOVA_CHECK_BURST_PROGRAM
#include "burst_test_fixture.inc"

struct ProgramConsumer {
    uint32_t calls = 0;
    Result<void> ConfigureComputeDraw(const ShaderModuleDesc& cs, const ShaderModuleDesc& vs,
                                      const ShaderModuleDesc& fs, bool indirect) {
        ++calls;
        if (cs.stage != ShaderStage::Compute || cs.metalBindings.Size() != 3 ||
            vs.stage != ShaderStage::Vertex || vs.metalBindings.Size() != 1 ||
            fs.stage != ShaderStage::Fragment || !fs.metalBindings.IsEmpty() ||
            cs.payloadDigest.Size() != 32 || cs.source.IsEmpty() || !indirect) {
            return Error{ErrorCode::IncompatibleContent, "test", "stage mismatch"};
        }
        return Result<void>::Success();
    }
};

bool LoadProgram() {
    HeapAllocator allocator;
    ProgramConsumer consumer;
    const auto load = [&](size_t bytes, uint32_t version) {
        return ios_host::ConfigureBurst(consumer, allocator.Context(), {kBurstBundle, bytes},
                                        version, kBurstMsl, true);
    };
    CHECK(!load(sizeof(kBurstBundle) - 1, kBurstMinimum));
    CHECK(!load(sizeof(kBurstBundle), kBurstMinimum + 1));
    CHECK(consumer.calls == 0);
    CHECK(load(sizeof(kBurstBundle), kBurstMinimum));
    CHECK(consumer.calls == 1 && allocator.ActiveCount() == 0);
    printf("NVSH v2 C++ reader and Metal descriptor consumer PASS (synthetic device libraries)\n");
    return true;
}
#endif
} // namespace

int main() {
#ifdef NOVA_CHECK_BURST_PROGRAM
    if (!LoadProgram()) return 1;
#endif
    if (!Run(false) || !Run(true)) return 1;
    printf("iOS burst adapter host-only contracts PASS, direct + indirect, no GPU execution\n");
    return 0;
}
