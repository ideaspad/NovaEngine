#include <math.h>
#include <stdio.h>
#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#if defined(NOVA_LIVE_PROPERTY_D3D12)
#include "property_d3d12_host.hpp"
#endif

namespace {
using namespace nova;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;
namespace pc = nova::presentation::contract;
using Op = ScriptUnifiedOpCode;
constexpr uint64_t kTexture = UINT64_C(0x1000200030004000);
constexpr uint32_t kWidth = 640u;
constexpr uint32_t kHeight = 384u;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); return false; } } while (false)
#define OK(x) do { auto status = (x); if (status.IsErr()) { const auto& error = status.GetError(); \
    fprintf(stderr, "FAIL %d %s code=%u %.*s\n", __LINE__, #x, static_cast<unsigned>(error.code), \
    static_cast<int>(error.message.Size()), error.message.Data()); return false; } } while (false)

struct Host final : IScriptHost2D {
    FixedArray<ScriptPresentationCmd, 24u> commands{};
    FixedArray<pc::CommandReceipt, 32u> receipts{};
    uint32_t count = 0u;
    uint32_t observed = 0u;
    bool cycle = false;
    uint32_t cycleStart = 0u;
    uint32_t cycleErrors = 0u;
    uint32_t cycleReceipts = 0u;
    uint64_t ackTarget = 0u;
    bool acked = false;
    bool resetWithSprite = false;
    bool sawOldReceipts = false;

    ScriptPresentationCmd& Add(Op op, uint32_t ref = 0u) noexcept {
        auto& c = commands[count++];
        c = {};
        c.opcode = op;
        c.targetLocalRef = ref;
        return c;
    }

    void Spawn(uint64_t id, float x, float y, uint32_t parent = 0u) noexcept {
        auto& c = Add(Op::PresPrefabInstantiate);
        c.assetGuid = 900u;
        c.uuidHigh = 1u;
        c.uuidLow = id;
        c.secondaryLocalRef = parent;
        c.f0 = x;
        c.f1 = y;
        c.f2 = c.f3 = 1.0f;
    }

    void Animate(uint32_t ref, uint64_t field, float from, float to, bool ui = false) noexcept {
        auto& c = Add(Op::PresTweenSequence, ref);
        c.keyA = 55u;
        c.keyB = field;
        c.u32A = static_cast<uint32_t>(ui ? pc::ClockDomain::UiUnscaled : pc::ClockDomain::VisualFrame);
        c.u32B = ui ? 0u : 1u; // Linear and InQuad
        c.f0 = from;
        c.f1 = to;
        c.f2 = 0.25f;
    }

    void Sprite(uint32_t ref, uint64_t texture = kTexture) noexcept {
        auto& c = Add(Op::PresSpriteBind, ref);
        c.keyA = 23u;
        c.assetGuid = texture;
        c.flags = 1u;
        c.f0 = 2.0f;
        c.f1 = -4.0f;
        c.f2 = c.f3 = 1.0f;
    }

    Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
    Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& out) const noexcept override { out = 0u; return {}; }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
    Result<void> Reset() noexcept override { return {}; }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x50524f5045525459); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        if (!resetWithSprite) return {};
        sawOldReceipts = world.ActivePresentationReceiptCount() != 0u;
        count = 0u;
        Spawn(10u, 90.0f, 90.0f);
        Sprite(1u);
        for (uint32_t i = 0u; i < count; ++i) {
            auto result = world.StagePresentationCommand(commands[i]);
            if (result.IsErr()) return result.GetError();
        }
        count = 0u;
        return {};
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        const auto pending = world.ActivePresentationReceiptCount();
        if (cycle) {
            for (uint32_t i = 0u; i < pending; ++i) {
                IScriptWorldContext::PresentationReceiptSummary entry{};
                if (!world.ReadActivePresentationReceiptAt(0u, entry)) {
                    ++cycleErrors;
                    break;
                }
                auto detail = world.QueryPresentationReceipt(entry.requestId);
                if (detail.IsErr()) return detail.GetError();
                if (entry.requestId > cycleStart) {
                    const auto& receipt = detail.Value();
                    if (receipt.status != pc::ReceiptStatus::Published ||
                        entry.requestId != cycleStart + cycleReceipts + 1u) {
                        fprintf(stderr, "cycle receipt %llu status %u code %u\n",
                                static_cast<unsigned long long>(entry.requestId),
                                static_cast<unsigned>(receipt.status), static_cast<unsigned>(receipt.errorCode));
                        ++cycleErrors;
                    }
                    ++cycleReceipts;
                }
                auto ack = world.AcknowledgePresentationReceipt(entry.requestId);
                if (ack.IsErr()) return ack.GetError();
            }
        }
        for (uint32_t i = 0u; !cycle && i < pending && i < receipts.Size(); ++i) {
            IScriptWorldContext::PresentationReceiptSummary receipt{};
            if (world.ReadActivePresentationReceiptAt(i, receipt) && receipt.requestId > 0u &&
                receipt.requestId <= receipts.Size()) {
                const auto detail = world.QueryPresentationReceipt(receipt.requestId);
                if (detail.IsErr()) return detail.GetError();
                receipts[receipt.requestId - 1u] = detail.Value();
                if (observed < receipt.requestId) observed = static_cast<uint32_t>(receipt.requestId);
            }
        }
        if (ackTarget != 0u) {
            const auto before = world.ActivePresentationReceiptCount();
            const auto result = world.AcknowledgePresentationReceipt(ackTarget);
            acked = result.IsOk() && before > 0u && world.ActivePresentationReceiptCount() == before - 1u &&
                    world.QueryPresentationReceipt(ackTarget).IsErr() &&
                    world.AcknowledgePresentationReceipt(ackTarget).IsErr();
            if (result.IsErr()) return result.GetError();
        }
        for (uint32_t i = 0u; i < count; ++i) {
            auto result = world.StagePresentationCommand(commands[i]);
            if (result.IsErr()) return result.GetError();
        }
        return {};
    }
};

#if defined(NOVA_LIVE_PROPERTY_D3D12)
bool Load(AllocatorContext alloc, const char* path, Array<uint8_t>& bytes) noexcept {
    FILE* file = nullptr;
    CHECK(fopen_s(&file, path, "rb") == 0 && file);
    (void)fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    rewind(file);
    bytes = Array<uint8_t>(alloc);
    bool ok = size > 0 && bytes.Reserve(static_cast<size_t>(size));
    for (long i = 0; i < size && ok; ++i) ok = bytes.TryPushBack(0u);
    if (ok) ok = fread(bytes.Data(), 1u, bytes.Size(), file) == bytes.Size();
    fclose(file);
    return ok;
}

// Test-only. Reuse the existing readbacks. Never truncate an earlier run.
bool dumpFrames = false;
bool withEmitter = false;
uint32_t imageIndex = 0u;

bool Record(Runtime2DApp& app, const char* phase, uint32_t binding, uint32_t frame,
            const uint8_t* image = nullptr) noexcept {
    if (!dumpFrames) return true;
    if (image) {
        char name[64]{};
        (void)snprintf(name, sizeof(name), "property-%03u.rgba", imageIndex);
        FILE* file = nullptr;
        CHECK(fopen_s(&file, name, "wbx") == 0 && file);
        constexpr size_t bytes = kWidth * kHeight * 4u;
        const size_t written = fwrite(image, 1u, bytes, file);
        CHECK(fclose(file) == 0 && written == bytes);
    }
    const auto snapshot = app.Snapshot();
    const auto telemetry = QueryRuntimePresentationTelemetry(app);
    printf("PROPERTY %s %u %u tick=%llu update=%llu visual=%llu paused=%u emitter=%u steps=%llu alive=%u image=%d\n",
           phase, binding, frame, static_cast<unsigned long long>(snapshot.simTick),
           static_cast<unsigned long long>(telemetry.presentationUpdateSeq),
           static_cast<unsigned long long>(telemetry.worldVisualAdvances), snapshot.paused ? 1u : 0u,
           withEmitter ? 1u : 0u, static_cast<unsigned long long>(snapshot.vfxStepCount),
           snapshot.vfxAliveParticles, image ? static_cast<int>(imageIndex) : -1);
    if (image) ++imageIndex;
    return true;
}

// Independent oracle for a solid cyan 8x8 sprite on the default unrotated viewport.
bool CheckPixels(rhi::IDevice& device, Runtime2DApp& app, float expectedX, float expectedY, const char* phase) noexcept {
    static uint8_t image[kWidth * kHeight * 4u]{};
    OK(device.WaitIdle());
    OK(nova::test::property::ReadPixels(device, app.ColorTexture(), {image, sizeof(image)}));
    CHECK(Record(app, phase, 0u, 0u, image));
    uint32_t count = 0u, sumX = 0u, sumY = 0u;
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            const auto* p = image + 4u * (y * kWidth + x);
            if (p[0] < 16u && p[1] > 240u && p[2] > 240u && p[3] > 240u) {
                ++count;
                sumX += x;
                sumY += y;
            }
        }
    }
    const float cx = count ? static_cast<float>(sumX) / count + 0.5f : -1.0f;
    const float cy = count ? static_cast<float>(sumY) / count + 0.5f : -1.0f;
    printf("draw pixels=%u center=(%.2f,%.2f) expected=(%.2f,%.2f)\n", count, cx, cy, expectedX, expectedY);
    CHECK(count == 64u && fabsf(cx - expectedX) <= 0.5f && fabsf(cy - expectedY) <= 0.5f);
    return true;
}
// Each binding has its own nonoverlapping 40x24 cell. Check the entire cell
// so a ghost at a previous position or a hidden sprite also fails the test.
bool CheckCell(rhi::IDevice& device, Runtime2DApp& app, uint32_t left, uint32_t top,
               uint32_t displacement, uint32_t binding, uint32_t frame) noexcept {
    static uint8_t image[kWidth * kHeight * 4u]{};
    OK(device.WaitIdle());
    OK(nova::test::property::ReadPixels(device, app.ColorTexture(), {image, sizeof(image)}));
    CHECK(Record(app, "sample", binding, frame, image));
    uint32_t mismatches = 0u;
    for (uint32_t y = 0u; y < 24u; ++y) {
        for (uint32_t x = 0u; x < 40u; ++x) {
            const auto* p = image + 4u * ((top + y) * kWidth + left + x);
            const bool magenta = p[0] > 240u && p[1] < 16u && p[2] > 240u && p[3] > 240u;
            const bool expected = x >= 6u + displacement && x < 14u + displacement && y >= 8u && y < 16u;
            if (magenta != expected) {
                if (mismatches == 0u) {
                    fprintf(stderr, "first differing pixel=(%u,%u) rgba=(%u,%u,%u,%u) magenta=%u\n",
                            left + x, top + y, static_cast<unsigned>(p[0]), static_cast<unsigned>(p[1]),
                            static_cast<unsigned>(p[2]), static_cast<unsigned>(p[3]), expected ? 1u : 0u);
                }
                ++mismatches;
            }
        }
    }
    if (mismatches) {
        fprintf(stderr, "cell=(%u,%u) dx=%u mismatches=%u\n", left, top, displacement, mismatches);
    }
    CHECK(mismatches == 0u);
    return true;
}
#endif

bool Run(AllocatorContext alloc, rhi::IDevice& device, const char* const* inputs) noexcept {
    Host host{};
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("property_live");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = kWidth;
    cfg.height = kHeight;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
#if defined(NOVA_LIVE_PROPERTY_D3D12)
    Array<uint8_t> manifest, package;
    CHECK(Load(alloc, inputs[1], manifest) && Load(alloc, inputs[2], package));
    cfg.shaderManifestV2 = manifest.AsSpan();
    cfg.builtinNvsh = package.AsSpan();
    cfg.buildId = StringView(inputs[3]);
    cfg.sessionId = 1u;
    cfg.enableCompatibilityEmitter = withEmitter;
#else
    (void)inputs;
#endif
    OK(app.Initialize(cfg));
    // Default games must not silently emit sample particles over the camera.
    // The explicit compatibility control keeps the old emitter but moves it
    // away from the pixel oracle. Its particle count is checked below.
    if (cfg.enableCompatibilityEmitter) {
        OK(app.SetActiveVfxPositionForTest(50000.0f, 50000.0f));
    } else {
        CHECK(app.SetActiveVfxPositionForTest(0.0f, 0.0f).IsErr());
    }
    uint8_t texels[8u * 8u * 4u]{};
    for (size_t i = 0u; i < sizeof(texels); i += 4u) {
        texels[i + 1u] = texels[i + 2u] = texels[i + 3u] = 255u;
    }
    // Texture is deliberately registered before lazy catalog/cache creation.
    OK(app.RegisterProjectTextureRGBA8(kTexture, 8u, 8u, {texels, sizeof(texels)}));
    const uint8_t empty[32] = {'N', 'P', 'A', 'C', 1u};
    PresentationMountOptions options{};
    options.explicitEmptyCatalog = true;
    OK(MountRuntimePresentationCatalog(app, {empty, sizeof(empty)}, {}, options));

    host.Spawn(1u, 24.0f, 12.0f);
    host.Spawn(2u, 100.0f, 80.0f, 1u);
    host.Animate(2u, 1u, 100.0f, 160.0f);
    host.Animate(2u, 2u, 80.0f, 110.0f, true);
    host.Sprite(2u);
    host.Sprite(2u); // Rebinding the same component must not double-draw.
    host.Sprite(2u, kTexture + 1u); // Missing image must not replace a working binding.
    host.Animate(3u, 1u, 0.0f, 4.0f); // 3 is a Tween, not an entity.
    host.Animate(2u, UINT64_C(0x100000001), 0.0f, 4.0f); // Narrowing would alias X.
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    PresentationSpriteSnapshot sprite{};
    CHECK(app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    CHECK(sprite.visible && sprite.flipX && !sprite.flipY && sprite.textureGuid == kTexture);
    CHECK(sprite.worldTransform.m02 == 126.0f && sprite.worldTransform.m12 == 88.0f);
    CHECK(QueryRuntimePresentationTelemetry(app).activeSpriteDraws == 1u);
    OK(device.WaitIdle());
    OK(app.RenderFrame());
#if defined(NOVA_LIVE_PROPERTY_D3D12)
    CHECK(CheckPixels(device, app, 126.0f, 88.0f, "start"));
#endif
    // Reuse local 1 and 2 for different objects. Their property keys must not clobber the first batch.
    host.Spawn(3u, 2.0f, 4.0f);
    host.Spawn(4u, 0.0f, 0.0f, 1u);
    host.Animate(2u, 1u, -12.0f, 49.0f);
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    CHECK(host.observed >= 9u);
    for (uint32_t i = 0u; i < 6u; ++i) CHECK(host.receipts[i].status == pc::ReceiptStatus::Published);
    for (uint32_t i = 6u; i < 9u; ++i) CHECK(host.receipts[i].status == pc::ReceiptStatus::Failed);
    CHECK(host.receipts[2].resultHandle.IsValid() && host.receipts[3].resultHandle.IsValid());
    for (uint32_t i = 0u; i < 3u; ++i) {
        OK(device.WaitIdle());
        OK(app.AdvanceFrame(1.0 / 60.0));
#if defined(NOVA_LIVE_PROPERTY_D3D12)
        CHECK(Record(app, "advance", 0u, i));
#endif
    }
    CHECK(host.observed == 12u && host.receipts[11].status == pc::ReceiptStatus::Published);
    CHECK(app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    CHECK(sprite.worldTransform.m02 > 126.0f && sprite.worldTransform.m02 < 141.0f);
    CHECK(sprite.worldTransform.m12 > 88.0f && sprite.worldTransform.m12 < 118.0f);
    const auto beforeRedraw = sprite;
    OK(device.WaitIdle());
    OK(app.RenderFrame());
    CHECK(app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    CHECK(sprite.commitVersion == beforeRedraw.commitVersion);
#if defined(NOVA_LIVE_PROPERTY_D3D12)
    CHECK(Record(app, "steady", 0u, 0u));
#endif
    app.SetPaused(true);
    for (uint32_t i = 0u; i < 18u; ++i) {
        OK(device.WaitIdle());
        OK(app.AdvanceFrame(1.0 / 60.0));
#if defined(NOVA_LIVE_PROPERTY_D3D12)
        CHECK(Record(app, "pause", 0u, i));
#endif
    }
    CHECK(app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    CHECK(sprite.worldTransform.m02 == beforeRedraw.worldTransform.m02 && sprite.worldTransform.m12 == 118.0f);
    app.SetPaused(false);
    for (uint32_t i = 0u; i < 18u; ++i) {
        OK(device.WaitIdle());
        OK(app.AdvanceFrame(1.0 / 60.0));
#if defined(NOVA_LIVE_PROPERTY_D3D12)
        CHECK(Record(app, "resume", 0u, i));
#endif
    }
    CHECK(app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    CHECK(sprite.worldTransform.m02 == 186.0f && sprite.worldTransform.m12 == 118.0f);
    CHECK(QueryRuntimePresentationTelemetry(app).extractedSpriteSegments == 1u);
    CHECK((app.Snapshot().vfxAliveParticles > 0u) == cfg.enableCompatibilityEmitter);
#if defined(NOVA_LIVE_PROPERTY_D3D12)
    CHECK(CheckPixels(device, app, 186.0f, 118.0f, "end"));
    OK(app.RenderFrame());
    CHECK(CheckPixels(device, app, 186.0f, 118.0f, "redraw"));
#endif
    // Deliberately fail after a successful acknowledgment. Both the old
    // receipt and the clock must survive the failure for the exact same retry.
    host.Spawn(5u, 94.0f, 16.0f);
    host.Animate(1u, 1u, 94.0f, 120.0f);
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    CHECK(host.observed == 14u);
    const auto playback = host.receipts[13].resultHandle;
    CHECK(playback.IsValid() && playback.slot != host.receipts[12].resultHandle.slot);
    auto control = [&](uint32_t action, uint32_t generation, uint32_t local = 0u) noexcept {
        auto& cmd = host.Add(Op::PresTweenControl, local);
        cmd.keyA = playback.slot;
        cmd.u32A = generation;
        cmd.u32B = action;
        if (action == 1u) cmd.f3 = 0.125f;
    };
    host.ackTarget = 1u;
    host.Spawn(6u, 90.0f, 90.0f);
    control(0u, playback.playGeneration, 1u);
    OK(device.WaitIdle());
    const auto beforeReject = app.Snapshot();
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(host.acked && app.Snapshot().simTick == beforeReject.simTick);
    CHECK(QueryRuntimePresentationTelemetry(app).activeReceipts == 14u);
    host.count = 0u;
    host.acked = false;
    control(0u, playback.playGeneration + 1u); // Stale receipt must not change play state.
    control(0u, playback.playGeneration);
    control(1u, playback.playGeneration);
    control(2u, playback.playGeneration);
    control(0u, playback.playGeneration);      // Released.
    auto& wrongKind = host.Add(Op::PresEffectRelease);
    wrongKind.keyA = playback.slot;
    wrongKind.u32A = playback.playGeneration;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    CHECK(host.acked);
    host.ackTarget = 0u;
    host.count = 0u;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    CHECK(host.observed == 20u && QueryRuntimePresentationTelemetry(app).activeReceipts == 19u);
    CHECK(host.receipts[14].status == pc::ReceiptStatus::Failed &&
          host.receipts[14].errorCode == pc::ContractError::StaleLease);
    for (uint32_t i = 15u; i <= 17u; ++i) CHECK(host.receipts[i].status == pc::ReceiptStatus::Published);
    for (uint32_t i = 18u; i <= 19u; ++i) {
        CHECK(host.receipts[i].status == pc::ReceiptStatus::Failed &&
              host.receipts[i].errorCode == pc::ContractError::NotFound);
    }
    // Exercise 65 actual sequential bindings through the production command
    // path, with a fresh entity and the same batch-local reference every time.
    for (size_t i = 0u; i < sizeof(texels); i += 4u) {
        texels[i] = 255u;
        texels[i + 1u] = 0u;
    }
    OK(app.RegisterProjectTextureRGBA8(kTexture + 2u, 8u, 8u, {texels, sizeof(texels)}));
    host.cycle = true;
    host.cycleStart = host.observed;
    for (uint32_t idx = 0u; idx < 65u; ++idx) {
        const uint64_t uuid = 1000u + idx;
        const uint32_t left = 50u + (idx % 13u) * 40u;
        const uint32_t top = 200u + (idx / 13u) * 24u;
        const float x = static_cast<float>(left + 8u);
        const float y = static_cast<float>(top + 16u);
        host.Spawn(uuid, x, y);
        host.Animate(1u, 1u, x, x + 18.0f);
        host.commands[1].f2 = 0.05f;
        host.Sprite(1u, kTexture + 2u);
        OK(device.WaitIdle());
        OK(app.StepFixedTicks(1u));
        host.count = 0u;
        // An explicit tick and a redraw are not visual updates. Per P10 §4
        // the first visual update publishes the start phase with zero delta.
        OK(device.WaitIdle());
        OK(app.RenderFrame());
        CHECK(app.InspectPresentationSprite(1u, uuid, 23u, sprite));
        CHECK(sprite.worldTransform.m02 == x + 2.0f && sprite.worldTransform.m12 == y - 4.0f);
#if defined(NOVA_LIVE_PROPERTY_D3D12)
        CHECK(Record(app, "bind", idx + 1u, 0u));
#endif
        for (uint32_t frame = 0u; frame <= 3u; ++frame) {
            OK(device.WaitIdle());
            OK(app.AdvanceFrame(1.0 / 60.0));
            const uint32_t dx = 2u * frame * frame; // InQuad over three updates.
            CHECK(app.InspectPresentationSprite(1u, uuid, 23u, sprite));
            CHECK(sprite.visible && sprite.textureGuid == kTexture + 2u);
            const auto extraction = QueryRuntimePresentationTelemetry(app);
            CHECK(extraction.extractedSpriteSegments > 0u && extraction.extractedSpriteItems == idx + 2u);
            const float expectedX = x + 2.0f + static_cast<float>(dx);
            if (fabsf(sprite.worldTransform.m02 - expectedX) > 0.001f) {
                fprintf(stderr, "binding=%u frame=%u x=%f expected=%f\n", idx + 1u, frame,
                        static_cast<double>(sprite.worldTransform.m02), static_cast<double>(expectedX));
            }
            CHECK(fabsf(sprite.worldTransform.m02 - expectedX) <= 0.001f);
            CHECK(sprite.worldTransform.m12 == y - 4.0f);
#if defined(NOVA_LIVE_PROPERTY_D3D12)
            CHECK(CheckCell(device, app, left, top, dx, idx + 1u, frame));
#endif
        }
        CHECK(host.cycleErrors == 0u && host.cycleReceipts == (idx + 1u) * 3u);
    }
    CHECK(QueryRuntimePresentationTelemetry(app).activeSpriteDraws == 66u);
    printf("bindings=65 receipts=%u component_samples=260\n", host.cycleReceipts);
#if defined(NOVA_LIVE_PROPERTY_D3D12)
    puts("D3D12 samples=260 compared_pixels=249600");
#endif
    // A ResetWorld batch at tick zero must not steal the next ordinary tick.
    host.resetWithSprite = true;
    OK(device.WaitIdle());
    OK(app.Restart());
    CHECK(!host.sawOldReceipts);
    CHECK(!app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    CHECK(app.SetActiveVfxPositionForTest(50000.0f, 50000.0f).IsOk() == cfg.enableCompatibilityEmitter);
    CHECK(app.InspectPresentationSprite(1u, 10u, 23u, sprite));
    CHECK(sprite.worldTransform.m02 == 92.0f && sprite.worldTransform.m12 == 86.0f);
    CHECK(QueryRuntimePresentationTelemetry(app).activeReceipts == 2u);
    host.Spawn(11u, 10.0f, 20.0f);
    host.Sprite(1u);
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    CHECK(app.InspectPresentationSprite(1u, 11u, 23u, sprite));
    CHECK(sprite.worldTransform.m02 == 12.0f && sprite.worldTransform.m12 == 16.0f);
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    CHECK(host.cycleErrors == 0u && host.cycleReceipts == 199u);
    CHECK(QueryRuntimePresentationTelemetry(app).activeReceipts == 0u);
#if !defined(NOVA_LIVE_PROPERTY_D3D12)
    // Both endpoints fit. The parent/child product stays finite, but the 8px
    // extent overflows during the middle of the animation. Exercise Null only.
    host.cycle = false;
    host.resetWithSprite = false;
    OK(device.WaitIdle());
    OK(app.Restart());
    host.Spawn(20u, 100.0f, 100.0f);
    host.Spawn(21u, 0.0f, 0.0f, 1u);
    host.Spawn(22u, 200.0f, 80.0f);
    host.Sprite(2u);
    host.commands[host.count - 1u].f0 = 0.0f;
    host.Sprite(2u);
    host.commands[host.count - 1u].keyA = 24u;
    host.commands[host.count - 1u].f0 = 16.0f; // Offset itself becomes non-finite. Hide until valid.
    host.Sprite(3u);
    host.Animate(1u, 7u, 1.0f, 0x1p64f);
    host.commands[host.count - 1u].u32B = 0u; // Linear.
    host.Animate(2u, 7u, 0x1p64f, 0x1p43f);
    host.commands[host.count - 1u].u32B = 0u;
    host.Animate(1u, 1u, 100.0f, 125.0f);
    host.Animate(2u, 4u, 1.0f, 0.0f);
    host.Animate(3u, 1u, 200.0f, 230.0f);
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    PresentationSpriteSnapshot held{}, offset{}, other{};
    for (uint32_t i = 1u; i <= 11u; ++i) {
        OK(device.WaitIdle());
        OK(app.AdvanceFrame(0.025));
        CHECK(app.InspectPresentationSprite(1u, 21u, 23u, sprite) && sprite.visible);
        CHECK(app.InspectPresentationSprite(1u, 21u, 24u, offset));
        CHECK(app.InspectPresentationSprite(1u, 22u, 23u, other) && other.visible);
        CHECK(offset.visible == (i == 1u || i == 11u));
        CHECK(sprite.holdingPreviousTransform == (i >= 3u && i <= 9u));
        CHECK(!offset.holdingPreviousTransform && !other.holdingPreviousTransform);
        if (i == 2u) {
            CHECK(sprite.worldTransform.m00 > 0x1p124f && sprite.worldTransform.m02 > 100.0f);
            held = sprite;
        } else if (i >= 3u && i <= 9u) {
            CHECK(sprite.worldTransform.m00 == held.worldTransform.m00);
            CHECK(sprite.worldTransform.m02 == held.worldTransform.m02);
            CHECK(sprite.colorRgba != held.colorRgba && other.worldTransform.m02 > 203.0f);
        } else if (i == 10u) {
            CHECK(sprite.worldTransform.m02 > 120.0f && sprite.worldTransform.m00 != held.worldTransform.m00);
        }
        if (i == 6u) {
            const auto observed = QueryRuntimePresentationTelemetry(app);
            const auto before = sprite;
            OK(device.WaitIdle());
            OK(app.RenderFrame());
            CHECK(QueryRuntimePresentationTelemetry(app).tweenStepsExecuted == observed.tweenStepsExecuted);
            CHECK(app.InspectPresentationSprite(1u, 21u, 23u, sprite));
            CHECK(sprite.commitVersion == before.commitVersion && sprite.colorRgba == before.colorRgba);
            CHECK(sprite.worldTransform.m00 == held.worldTransform.m00);
        }
    }
    CHECK(sprite.worldTransform.m00 == 0x1p107f && sprite.worldTransform.m02 == 125.0f);
    CHECK(offset.worldTransform.m00 == sprite.worldTransform.m00 && other.worldTransform.m02 == 232.0f);
#endif
    OK(device.WaitIdle());
    app.Shutdown();
    CHECK(!app.InspectPresentationSprite(1u, 2u, 23u, sprite));
    OK(device.WaitIdle());
    return true;
}
} // namespace

int main(int argc, char** argv) {
    HeapAllocator heap;
    const auto alloc = heap.Context();
#if defined(NOVA_LIVE_PROPERTY_D3D12)
    if (argc < 4 || argc > 6) return 2;
    for (int i = 4; i < argc; ++i) {
        if (!withEmitter && StringView(argv[i]) == StringView("--with-project-emitter")) withEmitter = true;
        else if (!dumpFrames && StringView(argv[i]) == StringView("--dump-rgba")) dumpFrames = true;
        else return 2;
    }
    const int status = nova::test::property::RunOnDevice(alloc, kWidth, kHeight, argv, Run);
    if (status != 0) return status;
    if (dumpFrames && imageIndex != 263u) return 3;
#else
    (void)argc;
    (void)argv;
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    if (dev.IsErr() || !Run(alloc, *dev.Value(), nullptr)) return 1;
    dev.Value().Reset();
#endif
    if (heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount()) return 4;
    puts("PASS script to presentation properties, pause, redraw, receipts, batch identity, zero leaks");
    return 0;
}
