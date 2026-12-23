#include <stdio.h>
#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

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

// Reject a large pool allocation after ResetWorld has already accepted the
// candidate. Both worlds must remain independently destructible at that point.
struct FaultAllocator final : IAllocator {
    AllocatorContext parent;
    const uint64_t id = NextAllocatorInstanceId();
    bool armed = false;
    bool fired = false;
    explicit FaultAllocator(AllocatorContext alloc) noexcept : parent(alloc) {}
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (armed && bytes >= 64u * 1024u) {
            armed = false;
            fired = true;
            return nullptr;
        }
        return parent.AllocateRaw(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return parent.DeallocateRaw(ptr, bytes, alignment);
    }
    uint64_t InstanceId() const noexcept override { return id; }
};

struct Host final : IScriptHost2D {
    FixedArray<ScriptPresentationCmd, 24u> commands{};
    FixedArray<pc::CommandReceipt, 32u> receipts{};
    uint32_t count = 0u;
    uint32_t observed = 0u;
    bool reject = false;
    bool restart = false;
    FaultAllocator* inject = nullptr;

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
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override {
        if (reject) return Error{ErrorCode::InvalidState, StringView("reject replacement")};
        if (inject) inject->armed = true;
        return {};
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (restart) return world.RequestRestart();
        const auto pending = world.ActivePresentationReceiptCount();
        for (uint32_t i = 0u; i < pending && i < receipts.Size(); ++i) {
            IScriptWorldContext::PresentationReceiptSummary receipt{};
            if (world.ReadActivePresentationReceiptAt(i, receipt) && receipt.requestId > 0u &&
                receipt.requestId <= receipts.Size()) {
                const auto detail = world.QueryPresentationReceipt(receipt.requestId);
                if (detail.IsErr()) return detail.GetError();
                receipts[receipt.requestId - 1u] = detail.Value();
                if (observed < receipt.requestId) observed = static_cast<uint32_t>(receipt.requestId);
            }
        }
        for (uint32_t i = 0u; i < count; ++i) {
            auto result = world.StagePresentationCommand(commands[i]);
            if (result.IsErr()) return result.GetError();
        }
        return {};
    }
};

bool Run(AllocatorContext alloc, rhi::IDevice& device) noexcept {
    FaultAllocator fault(alloc);
    Host host{};
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = MakeAllocatorContext(fault);
    cfg.device = &device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("world_live");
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
    OK(app.Initialize(cfg));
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
    host.Animate(1u, 1u, 24.0f, 100.0f);
    host.Sprite(1u);
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    OK(app.StepFixedTicks(1u));
    CHECK(host.observed == 3u);
    PresentationSpriteSnapshot sprite{};
    CHECK(app.InspectPresentationSprite(1u, 1u, 23u, sprite));
    CHECK(sprite.textureGuid == kTexture && sprite.worldTransform.m02 == 26.0f);
    const auto oldWorld = sprite.world;
    const auto oldTween = host.receipts[1].resultHandle;
    CHECK(oldTween.IsValid() && oldTween.world.raw == oldWorld);
    auto target = CreateRuntimeOffscreenTarget(app, 16u, 16u);
    CHECK(target.IsOk());
    OK(SetRuntimeOffscreenTargetCamera(app, target.Value(), OffscreenCameraConfig{}));
    UiSlotMountDesc slot{};
    slot.viewKey = StringView("stage_view");
    slot.targetSlot = target.Value();
    auto doc = MountRuntimeUiPresentationDocument(app, 1u, {&slot, 1u});
    CHECK(doc.IsOk() || doc.GetError().code == ErrorCode::UnsupportedPlatform);
    UiSlotAsyncTicketHandle ticket{};
    if (doc.IsOk()) {
        auto submitted = SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u);
        CHECK(submitted.IsOk());
        ticket = submitted.Value();
    }
    const auto old = QueryRuntimePresentationTelemetry(app);
    CHECK(old.presentationSceneNodeCount == 1u && old.activeSpriteDraws == 1u && old.activeTweenRoots == 1u);
    CHECK(old.activeReceipts == 3u && old.activeLogicalRenderTextures == 1u && old.catalogMounted);
    OK(device.WaitIdle());
    OK(app.RenderFrame());
    const auto camera = QueryRuntimeOffscreenTargetStatus(app, target.Value());
    CHECK(camera.IsOk() && camera.Value().hasCamera && camera.Value().renderCount > 0u);

    host.reject = true;
    CHECK(app.Restart().IsErr());
    host.reject = false;
    host.inject = &fault;
    const auto rejected = app.Restart();
    host.inject = nullptr;
    CHECK(fault.fired && rejected.IsErr() && rejected.Code() == ErrorCode::OutOfMemory);
    printf("late rejection %.*s\n", static_cast<int>(rejected.GetError().message.Size()),
           rejected.GetError().message.Data());
    const auto retained = QueryRuntimePresentationTelemetry(app);
    CHECK(retained.presentationSceneNodeCount == 1u && retained.activeSpriteDraws == 1u);
    CHECK(retained.activeTweenRoots == 1u && retained.activeReceipts == 3u);
    CHECK(retained.activeLogicalRenderTextures == 1u && retained.uiMountedDocuments == old.uiMountedDocuments);
    CHECK(app.InspectPresentationSprite(1u, 1u, 23u, sprite));
    CHECK(sprite.world == oldWorld && sprite.worldTransform.m02 == 26.0f);
    const auto retainedCamera = QueryRuntimeOffscreenTargetStatus(app, target.Value());
    CHECK(retainedCamera.IsOk() && retainedCamera.Value().contentVersion == camera.Value().contentVersion);
    if (ticket.IsValid()) {
        OK(DeliverRuntimeUiSlotAsyncTicket(app, ticket));
        auto next = SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u);
        CHECK(next.IsOk());
        ticket = next.Value();
    }

    OK(app.Restart());
    const auto now = QueryRuntimePresentationTelemetry(app);
    printf("after restart nodes=%u sprites=%u tweens=%u receipts=%u targets=%u docs=%u\n",
           now.presentationSceneNodeCount, now.activeSpriteDraws, now.activeTweenRoots, now.activeReceipts,
           now.activeLogicalRenderTextures, now.uiMountedDocuments);
    CHECK(now.presentationSceneNodeCount == 0u && now.activeSpriteDraws == 0u && now.activeTweenRoots == 0u);
    CHECK(now.activeReceipts == 0u && now.activeLogicalRenderTextures == 0u && now.uiMountedDocuments == 0u);
    CHECK(now.uiActiveLeases == 0u);
    CHECK(QueryRuntimeOffscreenTargetStatus(app, target.Value()).IsErr());
    CHECK(now.catalogMounted && old.catalogMountEpoch == now.catalogMountEpoch);
    CHECK(old.renderTextureDeviceEpoch == now.renderTextureDeviceEpoch);
    CHECK(!app.InspectPresentationSprite(1u, 1u, 23u, sprite));
    auto nextTarget = CreateRuntimeOffscreenTarget(app, 16u, 16u);
    CHECK(nextTarget.IsOk());
    auto nextCamera = QueryRuntimeOffscreenTargetStatus(app, nextTarget.Value());
    CHECK(nextCamera.IsOk() && !nextCamera.Value().hasCamera && !nextCamera.Value().renderCount);
    if (ticket.IsValid()) {
        slot.targetSlot = nextTarget.Value();
        OK(MountRuntimeUiPresentationDocument(app, 1u, {&slot, 1u}));
        auto current = SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u);
        CHECK(current.IsOk() && current.Value().ticketSeq > ticket.ticketSeq);
        CHECK(DeliverRuntimeUiSlotAsyncTicket(app, ticket).IsErr());
        OK(DeliverRuntimeUiSlotAsyncTicket(app, current.Value()));
    }

    host.Spawn(1u, 60.0f, 12.0f);
    host.Animate(1u, 1u, 60.0f, 100.0f);
    host.Sprite(1u);
    OK(app.StepFixedTicks(1u));
    host.count = 0u;
    OK(app.StepFixedTicks(1u));
    CHECK(host.observed == 6u);
    const auto nextTween = host.receipts[4].resultHandle;
    CHECK(nextTween.IsValid() && nextTween.session == oldTween.session && nextTween.slot > oldTween.slot);
    CHECK(nextTween.world.raw != oldWorld);
    CHECK(app.InspectPresentationSprite(1u, 1u, 23u, sprite));
    CHECK(sprite.world == nextTween.world.raw);
    CHECK(sprite.textureGuid == kTexture && sprite.worldTransform.m02 == 62.0f);
    CHECK(QueryRuntimePresentationTelemetry(app).activeTweenRoots == 1u);
    CHECK(QueryRuntimePresentationTelemetry(app).activeReceipts == 3u);
    for (uint32_t i = 0u; i < 3u; ++i) {
        OK(device.WaitIdle());
        OK(app.AdvanceFrame(1.0 / 60.0));
    }
    CHECK(app.InspectPresentationSprite(1u, 1u, 23u, sprite));
    CHECK(sprite.worldTransform.m02 > 62.0f && sprite.worldTransform.m02 < 102.0f);
    host.restart = true;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    CHECK(QueryRuntimePresentationTelemetry(app).activeReceipts == 0u);
    CHECK(QueryRuntimePresentationTelemetry(app).activeLogicalRenderTextures == 0u);
    CHECK(!app.InspectPresentationSprite(1u, 1u, 23u, sprite));
    host.restart = false;
    // Exceed the target table capacity without draining the old UI ticket
    // callbacks. Neither world-scoped logical slots nor leases can accumulate.
    const auto snapshot = app.ExportWorldSnapshot();
    for (uint32_t i = 0u; i < 18u; ++i) {
        OK(CreateRuntimeOffscreenTarget(app, 16u, 16u));
        if (doc.IsOk()) {
            slot.targetSlot = 0u;
            slot.sourceInstanceId = 100u + i;
            OK(MountRuntimeUiPresentationDocument(app, 1u, {&slot, 1u}));
            OK(SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u));
        }
        OK(app.ApplyWorldSnapshot(snapshot));
        const auto after = QueryRuntimePresentationTelemetry(app);
        CHECK(after.activeLogicalRenderTextures == 0u && after.uiActiveLeases == 0u);
        CHECK(after.catalogMountEpoch == old.catalogMountEpoch);
        CHECK(after.renderTextureDeviceEpoch == old.renderTextureDeviceEpoch);
    }
    OK(device.WaitIdle());
    app.Shutdown();
    OK(device.WaitIdle());
    return true;
}
} // namespace

int main() {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    if (dev.IsErr() || !Run(alloc, *dev.Value())) return 1;
    dev.Value().Reset();
    if (heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount()) return 4;
    puts("PASS presentation world replacement and rollback");
    return 0;
}
