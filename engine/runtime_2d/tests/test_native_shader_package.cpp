// G13 package contract. Link with the renderer built for the selected profile.
// This exercises the real RHI resource tables, without a hardware driver.
#include <stdio.h>

#include "device/device_base.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "renderer_2d.hpp"

namespace {

using namespace nova;
using namespace nova::runtime2d;

#define CHECK(expr) do { if (!(expr)) { printf("FAIL %d %s\n", __LINE__, #expr); return false; } } while (0)

class PackageDevice final : public rhi::DeviceBase {
public:
    PackageDevice(AllocatorContext allocator, rhi::BackendType backend) noexcept
        : DeviceBase(allocator, rhi::DeviceCaps{backend}, rhi::DeviceDesc{}) {}

    uint32_t created = 0;
    uint32_t destroyed = 0;
    uint32_t pipelines = 0;

private:
    void OnBackendCreate(rhi::ResourceKind kind, uint64_t, uint64_t) noexcept override {
        ++created;
        if (kind == rhi::ResourceKind::RenderPipeline) {
            ++pipelines;
        }
    }
    void OnBackendDestroy(rhi::ResourceKind, uint64_t, uint64_t) noexcept override { ++destroyed; }
};

bool Read(const char* path, Array<uint8_t>& bytes) {
#if defined(_MSC_VER)
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0) {
        return false;
    }
#else
    FILE* f = fopen(path, "rb");
#endif
    if (f == nullptr) {
        return false;
    }
    const long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    bool ok = size > 0 && size <= 64 * 1024 * 1024 &&
        fseek(f, 0, SEEK_SET) == 0 && bytes.Reserve(static_cast<size_t>(size));
    int value;
    while (ok && (value = fgetc(f)) != EOF) {
        if (!bytes.TryPushBack(static_cast<uint8_t>(value))) {
            ok = false;
            break;
        }
    }
    const bool complete = ok && !ferror(f) && bytes.Size() == static_cast<size_t>(size);
    fclose(f);
    return complete;
}

bool Exercise(AllocatorContext allocator, char** args) {
    const auto profile = rhi::ResolveGraphicsProfile(StringView(args[1]), StringView(args[2]));
    CHECK(profile != rhi::GraphicsProfile::Invalid);
    const auto backend = rhi::GraphicsBackend(profile);
    auto firstOwner = MakeUnique<PackageDevice>(allocator, allocator, backend);
    auto nextOwner = MakeUnique<PackageDevice>(allocator, allocator, backend);
    const auto other = backend == rhi::BackendType::Vulkan ? rhi::BackendType::WebGL2 : rhi::BackendType::Vulkan;
    auto wrongOwner = MakeUnique<PackageDevice>(allocator, allocator, other);
    CHECK(firstOwner.Get() && nextOwner.Get() && wrongOwner.Get());
    auto& first = *firstOwner;
    auto& next = *nextOwner;
    auto& wrong = *wrongOwner;
    CHECK(first.IsInitialized() && next.IsInitialized() && wrong.IsInitialized());
    Array<uint8_t> json(allocator), bundle(allocator);
    CHECK(Read(args[4], json) && Read(args[5], bundle));
    Renderer2DConfig config{};
    config.device = &first;
    config.allocator = allocator;
    config.buildId = StringView(args[3]);
    config.shaderManifestV2 = json.AsSpan();
    Renderer2D renderer;
    CHECK(renderer.Initialize(config).IsErr());
    CHECK(first.created == 0u && renderer.DeviceGeneration() == 0u);
    config.builtinNvsh = bundle.AsSpan();
    if (StringView(args[6]) == StringView("reject")) {
        auto result = renderer.Initialize(config);
        CHECK(result.IsErr() && result.GetError().code == ErrorCode::IncompatibleContent);
        CHECK(first.created == 0u);
        return true;
    }
    CHECK(StringView(args[6]) == StringView("accept"));
    config.buildId = StringView("invalid-build");
    CHECK(renderer.Initialize(config).IsErr());
    CHECK(first.created == 0u && renderer.DeviceGeneration() == 0u);
    config.buildId = StringView(args[3]);
    bundle.Data()[0] ^= 1u;
    CHECK(renderer.Initialize(config).IsErr());
    bundle.Data()[0] ^= 1u;
    CHECK(first.created == 0u && renderer.DeviceGeneration() == 0u);
    CHECK(first.created == first.destroyed);
    auto initialized = renderer.Initialize(config);
    if (initialized.IsErr()) {
        const Error error = initialized.GetError();
        printf("init error %u %.*s\n", error.position, static_cast<int>(error.message.Size()), error.message.Data());
        return false;
    }
    CHECK(first.pipelines == 10u && renderer.LastShaderWarmupStats().pipelineIndexEntries == 10u);
    CHECK(renderer.LastShaderWarmupStats().deviceEpoch == first.GetEpoch());
    json.Reset();
    bundle.Reset();
    const uint32_t before = first.destroyed;
    CHECK(renderer.RebindDevice(&wrong, nullptr).IsErr());
    CHECK(first.destroyed == before && wrong.created == 0u && renderer.DeviceGeneration() == 1u);
    CHECK(renderer.RebindDevice(&next, nullptr).IsOk());
    CHECK(first.created == first.destroyed && renderer.DeviceGeneration() == 2u);
    CHECK(next.pipelines == 10u && renderer.LastShaderWarmupStats().deviceEpoch == next.GetEpoch());
    CHECK(renderer.LastShaderWarmupStats().pipelineIndexEntries == 10u);
    renderer.Shutdown();
    CHECK(next.created == next.destroyed);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 7) {
        printf("usage: test_native_shader_package target backend buildId manifest bundle accept|reject\n");
        return 2;
    }
    nova::HeapAllocator heap;
    const bool ok = Exercise(heap.Context(), argv);
    printf("G13 CPU %s/%s %s %s\n", argv[1], argv[2], argv[6], ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
