#include <math.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "renderer_2d.hpp"
#include "presentation/vfx/live_vfx_playback.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"
#include "script_world_api.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_system.hpp"
#include "windows_vfx.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace nova::runtime2d {
struct WindowsVfxProbe {
    struct Point {
        float x, y, width;
        uint32_t birth;
    };
    struct Page {
        uint32_t head, count, lastStep, reserved;
        Point points[256];
    };
    static_assert(sizeof(Point) == 16 && sizeof(Page) == 16 * 257);

    static uint32_t BurstCount(const WindowsVfxBackend& backend) noexcept {
        return backend.m_observed.particleCount;
    }

    static bool Read(WindowsVfxBackend& backend, Page& page) noexcept {
        const auto& req = backend.m_observed;
        const auto* out = backend.Find(req.instanceId, req.playGeneration);
        if (!out || out->historyCapacity < 2u || out->historyCapacity > 256u) return false;
        return backend.m_device->ReadbackBuffer(out->committed, 0u,
            {reinterpret_cast<uint8_t*>(&page), (out->historyCapacity + 1u) * 16u}).IsOk();
    }

    static bool FailNextCandidate(WindowsVfxBackend& backend) noexcept {
        auto next = backend.m_observed;
        ++next.step;
        backend.m_failAfterCompute = true;
        const auto result = backend.DispatchDraw(next);
        backend.m_failAfterCompute = false;
        return result.IsErr() && result.GetError().message == StringView("injected pre-draw failure");
    }
};
} // namespace nova::runtime2d

namespace {
using namespace nova;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;
using namespace nova::rhi;

#define REQUIRE(expr) do { if (!(expr)) { printf("FAIL %d %s\n", __LINE__, #expr); return false; } } while (0)
#define OK(expr) do { auto result_ = (expr); if (result_.IsErr()) { \
    printf("FAIL %d %s code=%u %s\n", __LINE__, #expr, static_cast<unsigned>(result_.Code()), \
           result_.GetError().message.Data()); return false; } } while (0)

bool Load(AllocatorContext allocator, const char* dir, const char* name, Array<uint8_t>& bytes) noexcept {
    char path[1024]{};
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    REQUIRE(n > 0 && static_cast<size_t>(n) < sizeof(path));
    FILE* file = nullptr;
    REQUIRE(fopen_s(&file, path, "rb") == 0 && file != nullptr);
    (void)fseek(file, 0, SEEK_END);
    long length = ftell(file);
    rewind(file);
    bytes = Array<uint8_t>(allocator);
    bool ok = length > 0 && bytes.Reserve(static_cast<size_t>(length));
    for (long i = 0; i < length && ok; ++i) ok = bytes.TryPushBack(0u);
    if (ok) ok = fread(bytes.Data(), 1u, bytes.Size(), file) == bytes.Size();
    fclose(file);
    return ok;
}

class Host final : public IScriptHost2D {
public:
    bool play = false;
    float playScale = 1.0f;
    uint32_t playBurstCount = 0u;
    bool stageEvent = false, spawnAnchor = false, failPost = false;
    ScriptVfxEventRequest burst{};
    ScriptPresentationCmd control{};
    uint64_t query = 0u;
    nova::presentation::contract::CommandReceipt receipt{};
    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
        count = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5631585F42525354); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (stageEvent) {
            stageEvent = false;
            const auto event = world.StageVfxEvent(burst);
            if (event.IsErr()) return event;
            // Stage in this order deliberately. The anchor does not exist until the
            // candidate scene is refreshed, and the local x offset must be scaled.
            if (spawnAnchor) {
                ScriptSpawnEntityDesc anchor{};
                anchor.uuid = burst.attachEntityUuid;
                anchor.local = {100.0f, 184.0f, 0.0f, 2.0f, 1.0f};
                anchor.width = anchor.height = 0.0f;
                const auto spawn = world.QueueSpawnEntity(anchor);
                if (spawn.IsErr()) return spawn;
            }
            ScriptPresentationCmd quality{};
            quality.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
            quality.u32C = 1u;
            const auto result = world.StagePresentationCommand(quality);
            if (result.IsErr()) return result.GetError();
        }
        if (query != 0u) {
            auto result = world.QueryPresentationReceipt(query);
            if (result.IsErr()) return result.GetError();
            receipt = result.Value();
            auto ack = world.AcknowledgePresentationReceipt(query);
            query = 0u;
            if (ack.IsErr()) return ack.GetError();
        }
        if (control.keyA) {
            const auto staged = world.StagePresentationCommand(control);
            control = {};
            if (staged.IsErr()) return staged.GetError();
        }
        if (play) {
            play = false;
            ScriptPresentationCmd cmd{};
            cmd.opcode = ScriptUnifiedOpCode::PresEffectPlay;
            cmd.assetGuid = UINT64_C(0xAB00000000000001);
            cmd.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::VisualFrame);
            cmd.f0 = 320.0f;
            cmd.f1 = 192.0f;
            cmd.f2 = playScale;
            cmd.u32B = playBurstCount;
            auto staged = world.StagePresentationCommand(cmd);
            if (staged.IsErr()) return staged.GetError();
        }
        return Result<void>::Success();
    }
};

bool Play(Runtime2DApp& app, Host& host, IDevice& device, uint64_t query, bool accepted) noexcept {
    host.play = true;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.query = query;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    using namespace nova::presentation::contract;
    printf("request=%llu accepted=%u status=%u error=%u\n", static_cast<unsigned long long>(query),
           accepted ? 1u : 0u, static_cast<unsigned>(host.receipt.status),
           static_cast<unsigned>(host.receipt.errorCode));
    REQUIRE(host.receipt.status == (accepted ? ReceiptStatus::Published : ReceiptStatus::Failed));
    REQUIRE(host.receipt.resultHandle.IsValid() == accepted);
    REQUIRE((host.receipt.errorCode == ContractError::Ok) == accepted);
    return true;
}

// Exercise production presentation commands and ownership without a physical GPU.
// The simulated callback returns written Null render targets, never pixel evidence.
class LeaseTestDevice final : public DeviceBase {
public:
    LeaseTestDevice(AllocatorContext allocator, const DeviceDesc& desc) noexcept
        : DeviceBase(allocator, TestCaps(), desc) {}
private:
    static DeviceCaps TestCaps() noexcept {
        DeviceCaps caps = NullDevice::NullCaps();
        caps.features = caps.features | Feature::Compute | Feature::StorageBuffer;
        return caps;
    }
};

struct LeaseTestBackend {
    struct Slot {
        TextureHandle texture{};
        LiveVfxDispatch req{};
        unsigned draws = 0;
    };
    Slot slots[2]{};
    uint64_t high = 0u;
    unsigned prepares = 0, retires = 0, invalid = 0;
    enum class Fault { None, Prepare, Dispatch, WrongImage } fault = Fault::None;

    Slot* Find(uint64_t key, uint32_t generation) noexcept {
        for (auto& s : slots) {
            if (s.req.instanceId == key && s.req.playGeneration == generation) return &s;
        }
        return nullptr;
    }

    LiveVfxBackend Bind() noexcept {
        return {this, [](void* ctx, const LiveVfxDispatch& req) noexcept -> Result<void> {
            auto& self = *static_cast<LeaseTestBackend*>(ctx);
            ++self.prepares;
            if (req.instanceId <= self.high || self.Find(req.instanceId, req.playGeneration)) {
                ++self.invalid;
                return Error{ErrorCode::DuplicateKey, "lease", "key reused"};
            }
            self.high = req.instanceId;
            if (self.fault == Fault::Prepare) return Error{ErrorCode::InvalidState, "lease", "injected prepare"};
            for (auto& s : self.slots) {
                if (s.req.instanceId != 0u) continue;
                s.req = req;
                return {};
            }
            return Error{ErrorCode::OutOfCapacity, "lease", "slots full"};
        }, [](void* ctx, const LiveVfxDispatch& req) noexcept -> Result<LiveVfxImage> {
            auto& self = *static_cast<LeaseTestBackend*>(ctx);
            auto* s = self.Find(req.instanceId, req.playGeneration);
            if (!s) {
                ++self.invalid;
                return Error{ErrorCode::InvalidState, "lease", "draw missing"};
            }
            ++s->draws;
            if (self.fault == Fault::Dispatch) return Error{ErrorCode::InvalidState, "lease", "injected draw"};
            const uint64_t echo = self.fault == Fault::WrongImage ? self.slots[0].req.instanceId : req.instanceId;
            return LiveVfxImage{s->texture, 1u, 1u, echo, req.step, req.deviceGeneration, req.playGeneration};
        }, [](void* ctx, uint64_t key, uint32_t gen) noexcept {
            auto& self = *static_cast<LeaseTestBackend*>(ctx);
            auto* s = self.Find(key, gen);
            if (!s || !key) { ++self.invalid; return; }
            ++self.retires;
            s->req = {};
        }, true};
    }
};

bool CheckPlayOptions(AllocatorContext allocator, const char* input) noexcept {
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    LeaseTestDevice device(allocator, desc);
    REQUIRE(device.IsInitialized());
    Array<uint8_t> catalog, payload;
    REQUIRE(Load(allocator, input, "catalog.npac", catalog));
    REQUIRE(Load(allocator, input, "payloads.nbl", payload));
    PresentationAutoMountRequest req{};
    req.catalogBytes = catalog.AsSpan();
    req.payloadBytes = payload.AsSpan();
    req.enableCompute = true;
    req.defaultEffectMode = PresentationEffectMode::Auto;
    Host hosts[3];
    LeaseTestBackend backend;
    Runtime2DApp apps[3];
    for (uint32_t i = 0; i < 3u; ++i) {
        ProjectConfig cfg{};
        cfg.allocator = allocator;
        cfg.device = &device;
        cfg.scriptHost = &hosts[i];
        cfg.gameId = "overrides";
        cfg.buildId = "shared";
        cfg.initialSceneName = "stage_01";
        cfg.initialLocale = "en-US";
        cfg.sessionId = 400u + i;
        cfg.width = i == 0 ? 422u : (i == 1 ? 212u : 640u);
        cfg.height = i < 2u ? cfg.width : 384u;
        cfg.enableUi = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        OK(apps[i].Initialize(cfg));
        if (i < 2u) {
            OK(apps[i].RenderFrame());
            OK(device.WaitIdle());
            backend.slots[i].texture = apps[i].ColorTexture();
        }
    }
    auto& app = apps[2];
    auto& host = hosts[2];
    OK(app.SetPresentationVfxBackend(backend.Bind()));
    OK(app.AutoMountPresentationPackage(req));
    host.playScale = 2.0f;
    host.playBurstCount = 1u;
    REQUIRE(Play(app, host, device, 1u, true));
    host.playBurstCount = 2u; // Quad fixture maxParticles = 1.
    REQUIRE(Play(app, host, device, 2u, false));
    REQUIRE(host.receipt.errorCode == nova::presentation::contract::ContractError::OutOfCapacity);
    host.playBurstCount = 0u;
    host.playScale = 1.0e38f;
    REQUIRE(Play(app, host, device, 3u, false));
    REQUIRE(host.receipt.errorCode == nova::presentation::contract::ContractError::InvalidArgument);
    REQUIRE(backend.prepares == 1u && backend.retires == 0u);
    host.playScale = 1.0f;
    REQUIRE(Play(app, host, device, 4u, true));
    const auto& doubled = backend.slots[0].req;
    const auto& original = backend.slots[1].req;
    REQUIRE(doubled.textureSide == 422u && original.textureSide == 212u);
    REQUIRE(doubled.particleCount == 1u && original.particleCount == 1u);
    REQUIRE(doubled.velocityX == 240 && original.velocityX == 120);
    REQUIRE(doubled.sizeX == 60 && doubled.sizeY == 20 && original.sizeX == 30 && original.sizeY == 10);
    REQUIRE(doubled.angularVelocity == original.angularVelocity && doubled.angularVelocity == 1);
    host.playScale = 6.0f; // Beyond the live GPU image limit, but a valid CPU play.
    REQUIRE(Play(app, host, device, 5u, true));
    auto t = QueryRuntimePresentationTelemetry(app);
    REQUIRE(t.activeCpuVfxEffects == 1u && t.extractedCpuVfxQuads == 1u && t.extractedComputeVfxImages == 2u);
    req.mountCatalog = false;
    req.defaultEffectMode = PresentationEffectMode::ForceGpu;
    OK(app.AutoMountPresentationPackage(req));
    REQUIRE(Play(app, host, device, 6u, false));
    REQUIRE(host.receipt.errorCode == nova::presentation::contract::ContractError::UnsupportedPlatform);
    REQUIRE(backend.prepares == 2u && backend.retires == 0u);
    OK(device.WaitIdle());
    OK(app.SetPresentationVfxBackend({}));
    REQUIRE(backend.invalid == 0u && backend.retires == 2u);
    for (size_t i = 3u; i != 0u; --i) apps[i - 1u].Shutdown();
    OK(device.WaitIdle());
    puts("PASS scaled play, rejected overrides, independent sibling, automatic fallback and forced rejection");
    return true;
}


bool CheckSharedLeases(AllocatorContext allocator, const char* input) noexcept {
    std::atomic<uint64_t> saturated{UINT64_MAX - 1u};
    REQUIRE(nova::runtime2d::internal::ReserveLiveVfxLeaseKey(saturated) == UINT64_MAX);
    REQUIRE(nova::runtime2d::internal::ReserveLiveVfxLeaseKey(saturated) == 0u);
    REQUIRE(nova::runtime2d::internal::ReserveLiveVfxLeaseKey(saturated) == 0u);
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    LeaseTestDevice device(allocator, desc);
    REQUIRE(device.IsInitialized());
    Array<uint8_t> catalog, payload;
    REQUIRE(Load(allocator, input, "catalog.npac", catalog));
    REQUIRE(Load(allocator, input, "payloads.nbl", payload));
    PresentationAutoMountRequest req{};
    req.catalogBytes = catalog.AsSpan();
    req.payloadBytes = payload.AsSpan();
    req.enableCompute = true;
    LeaseTestBackend backend;
    for (const bool sameSession : {false, true}) {
        req.defaultEffectMode = sameSession ? PresentationEffectMode::ForceGpu : PresentationEffectMode::Auto;
        const uint64_t previousKey = backend.high;
        backend = {};
        backend.high = previousKey;
        Host hosts[5];
        Runtime2DApp apps[5];
        for (uint32_t i = 0; i < 5u; ++i) {
            ProjectConfig cfg{};
            cfg.allocator = allocator;
            cfg.device = &device;
            cfg.scriptHost = &hosts[i];
            cfg.gameId = "lease";
            cfg.buildId = "shared";
            cfg.initialSceneName = "stage_01";
            cfg.initialLocale = "en-US";
            cfg.sessionId = (i < 2u || !sameSession) ? 100u + i : 102u;
            // Donor render targets match the cooked quad fixture's textureSide.
            cfg.width = i < 2u || i == 4u ? 212u : 640u;
            cfg.height = i < 2u || i == 4u ? 212u : 384u;
            cfg.enableUi = false;
            cfg.workerThreadCount = 0u;
            cfg.simulationMode = SimulationMode::ScriptDriven;
            cfg.simulationModeExplicit = true;
            cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
            OK(apps[i].Initialize(cfg));
            if (i < 2u) {
                OK(apps[i].RenderFrame());
                OK(device.WaitIdle());
                backend.slots[i].texture = apps[i].ColorTexture();
            } else {
                OK(apps[i].SetPresentationVfxBackend(backend.Bind()));
                OK(apps[i].AutoMountPresentationPackage(req));
            }
        }
        auto& a = apps[2];
        auto& b = apps[3];
        auto& c = apps[4];
        REQUIRE(Play(a, hosts[2], device, 1u, true));
        REQUIRE(Play(b, hosts[3], device, 1u, true));
        const auto handleA = hosts[2].receipt.resultHandle;
        const auto handleB = hosts[3].receipt.resultHandle;
        REQUIRE(handleA.slot == handleB.slot && handleA.playGeneration == handleB.playGeneration);
        REQUIRE((handleA == handleB) == sameSession);
        auto& x = backend.slots[0];
        auto& y = backend.slots[1];
        const uint64_t keyA = x.req.instanceId;
        const uint64_t keyB = y.req.instanceId;
        REQUIRE(keyA > previousKey && keyB > keyA && x.req.worldKey == y.req.worldKey);
        REQUIRE(x.req.playGeneration == y.req.playGeneration && x.req.deviceGeneration == y.req.deviceGeneration);
        REQUIRE(x.req.textureSide == 212u && y.req.textureSide == x.req.textureSide);
        REQUIRE(x.draws > 0u && y.draws > 0u && backend.prepares == 2u && backend.retires == 0u);
        OK(b.SetPresentationVfxBackend({}));
        REQUIRE(backend.retires == 1u && x.req.instanceId == keyA && y.req.instanceId == 0u);
        OK(b.SetPresentationVfxBackend(backend.Bind()));
        OK(b.RenderFrame());
        OK(device.WaitIdle());
        REQUIRE(backend.prepares == 3u && y.req.instanceId > keyB && x.req.instanceId == keyA);
        OK(b.SetPresentationVfxBackend({}));
        using Fault = LeaseTestBackend::Fault;
        backend.fault = Fault::Prepare;
        REQUIRE(Play(c, hosts[4], device, 1u, false));
        REQUIRE(backend.retires == 2u);
        backend.fault = Fault::Dispatch;
        REQUIRE(Play(c, hosts[4], device, 2u, false));
        REQUIRE(backend.retires == 3u);
        backend.fault = Fault::WrongImage;
        REQUIRE(Play(c, hosts[4], device, 3u, false));
        REQUIRE(backend.retires == 4u);
        backend.fault = Fault::None;
        // Both targets are initialized, sampleable and carry the correct lease metadata.
        // B has the wrong extent. C matches the extent but would sample its own destination.
        OK(c.RenderFrame());
        OK(device.WaitIdle());
        const auto valid = y.texture;
        y.texture = b.ColorTexture();
        REQUIRE(Play(c, hosts[4], device, 4u, false));
        REQUIRE(backend.retires == 5u && y.req.instanceId == 0u && x.req.instanceId == keyA);
        y.texture = c.ColorTexture();
        REQUIRE(Play(c, hosts[4], device, 5u, false));
        REQUIRE(backend.retires == 6u && y.req.instanceId == 0u && x.req.instanceId == keyA);
        y.texture = valid;
        REQUIRE(Play(c, hosts[4], device, 6u, true));
        OK(c.RenderFrame());
        OK(device.WaitIdle());
        REQUIRE(x.req.instanceId == keyA && y.req.instanceId > keyB && backend.prepares == 9u);
        const unsigned draws = x.draws;
        const auto resident = x.texture;
        x.texture = b.ColorTexture();
        REQUIRE(a.AdvanceFrame(1.0 / 60.0).Code() == ErrorCode::InvalidState);
        REQUIRE(backend.retires == 6u && x.req.instanceId == keyA && x.draws == draws + 1u);
        x.texture = resident;
        OK(a.RenderFrame());
        OK(device.WaitIdle());
        REQUIRE(x.draws == draws + 2u && x.req.instanceId == keyA && backend.prepares == 9u);
        OK(a.SetPresentationVfxBackend({}));
        REQUIRE(x.req.instanceId == 0u && y.req.instanceId == backend.high);
        OK(c.SetPresentationVfxBackend({}));
        REQUIRE(backend.retires == 8u && backend.invalid == 0u && y.req.instanceId == 0u);
        for (size_t i = 5u; i > 0u; --i) apps[i - 1].Shutdown();
        OK(device.WaitIdle());
        printf("PASS Shared leases sameSession=%d logical=%u keys=%llu,%llu..%llu prepares=%u retires=%u\n",
               sameSession ? 1 : 0, handleA.slot, static_cast<unsigned long long>(keyA),
               static_cast<unsigned long long>(keyB), static_cast<unsigned long long>(backend.high),
               backend.prepares, backend.retires);
    }
    return true;
}


bool Pixels(D3D12Device& device, Runtime2DApp& app, uint64_t& outHash, uint32_t& bright,
            uint32_t expectedCenterX = 0u) noexcept {
    static uint8_t pixels[640u * 384u * 4u];
    static uint32_t sample = 0u;
    OK(device.WaitIdle());
    OK(device.Readback(app.ColorTexture(), {pixels, sizeof(pixels)}));
    char path[96]{};
    (void)snprintf(path, sizeof(path), "runtime-vfx-%03u-640x384.rgba", sample++);
    FILE* file = nullptr;
    REQUIRE(fopen_s(&file, path, "wb") == 0 && file != nullptr);
    const size_t written = fwrite(pixels, 1u, sizeof(pixels), file);
    REQUIRE(fclose(file) == 0 && written == sizeof(pixels));
    outHash = UINT64_C(14695981039346656037);
    bright = 0u;
    uint64_t sumX = 0, sumY = 0;
    for (size_t i = 0; i < sizeof(pixels); i += 4u) {
        for (size_t c = 0u; c < 4u; ++c) {
            outHash = (outHash ^ pixels[i + c]) * UINT64_C(1099511628211);
        }
        if (pixels[i] > 230 && pixels[i + 1u] > 230 && pixels[i + 2u] > 230) {
            ++bright;
            sumX += (i / 4u) % 640u;
            sumY += (i / 4u) / 640u;
        }
    }
    printf("pixel_hash=%016llx bright=%u\n", static_cast<unsigned long long>(outHash), bright);
    if (expectedCenterX) {
        // Independent of the shader, this fixture travels 120 pixels/s at 60 FPS.
        REQUIRE(bright >= 285u && bright <= 315u);
        const double x = static_cast<double>(sumX) / bright + 0.5;
        const double y = static_cast<double>(sumY) / bright + 0.5;
        printf("burst_center=%.3f,%.3f\n", x, y);
        REQUIRE(x > expectedCenterX - 0.5 && x < expectedCenterX + 0.5);
        REQUIRE(y > 191.5 && y < 192.5);
    }
    return true;
}

enum class Case {
    Cpu, Auto, MissingBackend, MissingVariant, UnsupportedTrail, Burst, Trail,
    AutoMissingVariant, AutoTrail, AutoDisabled, ForceDisabled, AutoWide, ForceWide,
    TimedQuad, TimedTrail, TimedRing, LegacyAuto, LegacyForce,
    StopBefore, StopLive, StopTail, StopCpu,
    StageCpu, StageGpu, StageDefault, TimedCompat
};

bool CandidateSpawn(AllocatorContext allocator) noexcept {
    struct Inspect final : vfx::IEffectOutput {
        uint32_t count = 0;
        uint64_t lastId = 0;
        vfx::OutputType Type() const noexcept override { return vfx::OutputType::CanvasQuad; }
        Result<void> ExtractCPU(const vfx::ParticleBufferSoA&, const vfx::EffectInstanceState& instance,
                                vfx::RenderExtractionContext&) noexcept override {
            ++count;
            lastId = instance.instanceId;
            return {};
        }
    } inspect;
    vfx::VfxSystem system, control;
    vfx::EmitterDesc desc{};
    desc.emitterId = 63u;
    desc.burstCount = 1u;
    desc.bursts[0] = {0.0f, 3u, 1u, 0.1f};
    desc.outputCount = 1u;
    desc.outputs[0].type = vfx::OutputType::CanvasQuad;
    const auto emitter = vfx::CompileEmitter(desc);
    OK(emitter);
    for (auto* s : {&system, &control}) {
        OK(s->Initialize(allocator, {}, 2u));
        OK(s->SpawnEmitter(emitter.Value(), 1u));
        OK(s->PrepareFixedStep(1u, 1.0f / 60.0f));
        REQUIRE(s->CommitPreparedStep());
    }
    OK(system.RegisterOutput(&inspect));
    const auto original = system.ComputeStateFingerprint();
    REQUIRE(original == control.ComputeStateFingerprint());
    const auto saved = system.LastCapabilityReport();
    const auto generation = system.NextGeneration();
    const vfx::EffectInstanceHandle live{0u, 1u};
    const auto* liveBuffer = system.TryGetParticleBuffer(live);
    REQUIRE(liveBuffer && liveBuffer->aliveCount == 3u);
    desc.simulation.simMode = vfx::SimMode::ForceGpu;
    const auto rejected = vfx::CompileEmitter(desc);
    OK(rejected);
    REQUIRE(system.PrepareSpawnEmitter(rejected.Value(), 1u, {}).Code() == ErrorCode::UnsupportedPlatform);
    desc.simulation.simMode = vfx::SimMode::Auto;
    auto asset = vfx::CompileEffectAsset({63u, {&desc, 1u}}, allocator);
    REQUIRE(asset.IsOk());
    const auto staged = system.PrepareSpawnEffect(asset.Value(), 1u, {});
    OK(staged);
    REQUIRE(staged.Value() == generation && system.HasPreparedSpawn());
    REQUIRE(!system.IsAlive({1u, generation}));
    REQUIRE(system.DestroyEffect(live).Code() == ErrorCode::InvalidState);
    REQUIRE(system.SpawnEffect(asset.Value(), 1u).Code() == ErrorCode::InvalidState);
    REQUIRE(system.PrepareFixedStep(2u, 1.0f / 60.0f).Code() == ErrorCode::InvalidState);
    REQUIRE(system.StepFixed(1u, 1.0f / 60.0f).Code() == ErrorCode::InvalidState);
    REQUIRE(system.AdvanceGenerationFloor(UINT32_MAX).Code() == ErrorCode::InvalidState);
    system.DiscardPreparedStep();
    REQUIRE(system.HasPreparedSpawn() && !system.CommitPreparedStep());
    vfx::RenderExtractionContext extraction{};
    extraction.worldKey = 1u;
    OK(system.Extract(extraction));
    REQUIRE(inspect.count == 1u && inspect.lastId == 1u);
    system.DiscardPreparedSpawn();
    system.DiscardPreparedSpawn();
    REQUIRE(!system.HasPreparedSpawn() && !system.CommitPreparedSpawn().IsValid());
    REQUIRE(system.ComputeStateFingerprint() == original && system.NextGeneration() == generation);
    REQUIRE(system.TryGetParticleBuffer(live) == liveBuffer && liveBuffer->aliveCount == 3u);
    REQUIRE(system.SimulationTickCount() == 1u && system.LastPublishedStepTick() == 1u);
    const auto& after = system.LastCapabilityReport();
    REQUIRE(after.supported == saved.supported && after.requestedMode == saved.requestedMode &&
            after.resolvedBackend == saved.resolvedBackend && after.diagnostic == saved.diagnostic &&
            after.missingFeatures == saved.missingFeatures && after.deviceTier == saved.deviceTier &&
            after.deviceBackend == saved.deviceBackend && after.reason == saved.reason);
    OK(system.PrepareFixedStep(2u, 1.0f / 60.0f));
    REQUIRE(system.PrepareSpawnEffect(asset.Value(), 1u, {}).Code() == ErrorCode::InvalidState);
    system.DiscardPreparedSpawn();
    REQUIRE(system.HasPreparedStep() && system.PreparedTargetTick() == 2u);
    REQUIRE(system.CommitPreparedStep());
    OK(control.PrepareFixedStep(2u, 1.0f / 60.0f));
    REQUIRE(control.CommitPreparedStep());
    OK(system.PrepareSpawnEffect(asset.Value(), 1u, {}));
    const auto published = system.CommitPreparedSpawn();
    const auto golden = control.SpawnEffect(asset.Value(), 1u);
    REQUIRE(golden.IsOk() && published == golden.Value() && published.generation == generation);
    REQUIRE(system.ComputeStateFingerprint() == control.ComputeStateFingerprint());
    REQUIRE(system.LastCapabilityReport().requestedMode == vfx::SimMode::Auto);
    inspect = {};
    OK(system.Extract(extraction));
    REQUIRE(inspect.count == 2u && inspect.lastId == 2u);
    REQUIRE(system.PrepareSpawnEmitter(emitter.Value(), 1u, {}).Code() == ErrorCode::OutOfCapacity);
    OK(system.DestroyEffect(published));
    OK(system.AdvanceGenerationFloor(UINT32_MAX));
    OK(system.PrepareSpawnEmitter(emitter.Value(), 1u, {}));
    system.DiscardPreparedSpawn();
    REQUIRE(!system.IsGenerationExhausted() && system.NextGeneration() == UINT32_MAX);
    OK(system.PrepareSpawnEmitter(emitter.Value(), 1u, {}));
    REQUIRE(system.CommitPreparedSpawn().generation == UINT32_MAX && system.IsGenerationExhausted());
    OK(control.DestroyEffect(live));
    OK(control.PrepareSpawnEmitter(emitter.Value(), 1u, {}));
    vfx::VfxSystem transferred(std::move(control));
    REQUIRE(!control.CommitPreparedSpawn().IsValid());
    REQUIRE(transferred.HasPreparedSpawn());
    transferred.Shutdown();
    REQUIRE(!transferred.HasPreparedSpawn() && !transferred.CommitPreparedSpawn().IsValid());
    puts("detached spawn retry matched immediate spawn: generation=2 instance=2; last generation released only at commit");
    return true;
}

bool BurstStyle(AllocatorContext allocator) noexcept {
    vfx::VfxSystem system;
    OK(system.Initialize(allocator, {}));
    system.SetActiveWorld(1u);
    vfx::EmitterDesc desc{};
    desc.emitterId = 1u;
    desc.simulation.maxParticles = 8u;
    desc.simulation.localSpace = false;
    desc.simulation.simMode = vfx::SimMode::CpuOnly;
    desc.spawnRate = 0.0f;
    desc.lifetimeMin = desc.lifetimeMax = 1.0f;
    desc.velocityMin = desc.velocityMax = vfx::Vec3(3.0f, 4.0f, 0.0f);
    desc.sizeOverLife.keyCount = desc.colorOverLife.keyCount = 2u;
    desc.sizeOverLife.keys[0] = {0.0f, Vec2(10.0f, 10.0f)};
    desc.sizeOverLife.keys[1] = {1.0f, Vec2(6.0f, 6.0f)};
    desc.colorOverLife.keys[0] = {0.0f, 0xFFFFFFFFu};
    desc.colorOverLife.keys[1] = {1.0f, 0xFFFFFFFFu};
    auto compiled = vfx::CompileEmitter(desc);
    OK(compiled);
    const auto spawned = system.SpawnEmitter(compiled.Value(), 1u, {});
    OK(spawned);
    const auto target = spawned.Value();
    const vfx::FixedStepBurst burst{target, Vec2(320, 192), Vec2(0, -1), 8u, 0xFFFDE047u, 2.0f};
    const auto before = system.ComputeStateFingerprint();
    const vfx::FixedStepBurst overflow[] = {burst, burst};
    REQUIRE(system.PrepareFixedStepWithBursts(1u, 0.25f, {overflow, 2u}).Code() == ErrorCode::OutOfCapacity);
    REQUIRE(!system.HasPreparedStep() && system.ComputeStateFingerprint() == before);
    OK(system.PrepareFixedStepWithBursts(1u, 0.25f, {&burst, 1u}));
    system.DiscardPreparedStep();
    REQUIRE(system.ComputeStateFingerprint() == before);
    OK(system.PrepareFixedStepWithBursts(1u, 0.25f, {&burst, 1u}));
    REQUIRE(system.CommitPreparedStep());
    REQUIRE(system.LastStepCost().spawnInitialized == 8u && system.LastStepCost().spawnRequests == 8u);
    for (uint32_t tick = 1; tick <= 4; ++tick) {
        const auto* buf = system.TryGetParticleBuffer(target);
        REQUIRE(buf && buf->aliveCount == 8u && buf->totalSpawned == 8u);
        for (uint32_t i = 0; i < 8u; ++i) {
            REQUIRE(buf->velocities[i].x == 0.0f && buf->velocities[i].y == -5.0f);
            REQUIRE(buf->positions[i].x == 320.0f && buf->positions[i].y == 192.0f - 1.25f * (tick - 1));
            REQUIRE(buf->colorsRGBA[i] == 0xFFFDE047u && buf->sizes[i].x == 22.0f - 2.0f * tick);
        }
        OK(system.PrepareFixedStep(tick + 1u, 0.25f));
        REQUIRE(system.CommitPreparedStep());
    }
    REQUIRE(system.TryGetParticleBuffer(target)->aliveCount == 0u);
    auto ordinary = burst;
    ordinary.tintRgba = 0xFFFFFFFFu;
    ordinary.scale = 1.0f;
    ordinary.direction = {};
    OK(system.PrepareFixedStepWithBursts(6u, 0.25f, {&ordinary, 1u}));
    REQUIRE(system.CommitPreparedStep());
    const auto* refilled = system.TryGetParticleBuffer(target);
    REQUIRE(refilled && refilled->aliveCount == 8u && refilled->totalSpawned == 16u);
    REQUIRE(refilled->sizes[0].x == 10.0f && refilled->colorsRGBA[0] == 0xFFFFFFFFu);
    REQUIRE(refilled->velocities[0].x == 3.0f && refilled->velocities[0].y == 4.0f);
    puts("burst style frames=4 initialized=8 dropped=0 lifetime=1 direction=(0,-5) tint=fffde047 scale=2");
    return true;
}

bool Events(Runtime2DApp& app, Host& host, IDevice& device, WindowsVfxBackend& backend,
            D3D12Device* gpu, Case test, uint64_t empty) noexcept {
    using namespace nova::presentation::contract;
    const bool compat = test == Case::StageDefault;
    const bool compute = test == Case::StageGpu;
    ScriptVfxEventRequest ev{};
    ev.effectAssetId = compat ? 0u : UINT64_C(0xAB00000000000001);
    ev.burstCount = compat ? 8u : 1u;
    ev.attachEntityUuid = {1u, 1u};
    ev.x = 17.0f;
    ev.y = 8.0f;
    if (compat) {
        ev.dirY = -1.0f;
        ev.tintRgba = 0xFFFDE047u;
        ev.scale = 2.0f;
    }
    const auto attempt = [&](ScriptVfxEventRequest request, bool spawn, bool fail) -> bool {
        OK(device.WaitIdle());
        const auto tick = app.Snapshot().simTick;
        host.burst = request;
        host.stageEvent = true;
        host.spawnAnchor = spawn;
        const auto result = app.StepFixedTicks(1u);
        printf("op8 fail=%u code=%u tick=%llu\n", fail ? 1u : 0u, static_cast<unsigned>(result.Code()),
               static_cast<unsigned long long>(app.Snapshot().simTick));
        REQUIRE(result.IsErr() == fail);
        REQUIRE(app.Snapshot().simTick == tick + (fail ? 0u : 1u));
        if (fail) {
            app.ClearLastError();
            const auto tel = QueryRuntimePresentationTelemetry(app);
            REQUIRE(!tel.activeCpuVfxEffects && !tel.computeRoutedEffects);
            REQUIRE(!tel.activeReceipts && !tel.committedPresentationOps && !tel.committedPresentationBatches);
        }
        return true;
    };
    ScriptVfxEventRequest invalid = ev;
    invalid.burstCount = 0u;
    REQUIRE(attempt(invalid, false, true));
    invalid = ev;
    invalid.scale = 0.0f;
    REQUIRE(attempt(invalid, false, true));
    invalid = ev;
    invalid.x = NAN;
    REQUIRE(attempt(invalid, false, true));
    invalid = ev;
    invalid.dirY = INFINITY;
    REQUIRE(attempt(invalid, false, true));
    REQUIRE(attempt(ev, false, true)); // missing attachment
    if (!compat) {
        invalid = ev;
        invalid.attachEntityUuid = {};
        invalid.effectAssetId = 0u;
        REQUIRE(attempt(invalid, false, true)); // no implicit default
        invalid.effectAssetId = ev.effectAssetId + 1u;
        REQUIRE(attempt(invalid, false, true));
        invalid.effectAssetId = ev.effectAssetId;
        invalid.burstCount = 2u;
        REQUIRE(attempt(invalid, false, true));
        invalid.burstCount = 1u;
        invalid.dirY = 1;
        REQUIRE(attempt(invalid, false, true));
        invalid.dirY = 0;
        invalid.tintRgba = 0xFFFF0000u;
        REQUIRE(attempt(invalid, false, true));
        invalid.tintRgba = 0xFFFFFFFFu;
        invalid.scale = 2.0f;
        REQUIRE(attempt(invalid, false, true));
    } else {
        invalid = ev;
        invalid.burstCount = 32u;
        REQUIRE(attempt(invalid, true, true));
    }
    host.failPost = true;
    REQUIRE(attempt(ev, true, true));
    host.failPost = false;
    REQUIRE(attempt(ev, true, false));
    const auto batch = QueryRuntimePresentationTelemetry(app);
    REQUIRE(batch.committedPresentationBatches == 1u && batch.committedPresentationOps == (compat ? 1u : 2u));
    REQUIRE(batch.activeReceipts == (compat ? 1u : 2u));
    OK(device.WaitIdle());
    OK(app.RenderFrame());
    if (compat) {
        // Four authored particles and one rate particle, plus exactly eight requested ones.
        const auto count = app.LastVfxRenderStats().particlesTraversed;
        printf("op8 default count=%llu\n", static_cast<unsigned long long>(count));
        REQUIRE(count == 13u);
    } else {
        host.query = 1u;
        OK(device.WaitIdle());
        OK(app.StepFixedTicks(1u));
        REQUIRE(host.receipt.status == ReceiptStatus::Published && host.receipt.resultHandle.IsValid());
        REQUIRE(host.receipt.opOrdinal == 1u);
        OK(device.WaitIdle());
        OK(app.AdvanceFrame(1.0 / 60.0));
        const auto tel = QueryRuntimePresentationTelemetry(app);
        REQUIRE(tel.computeRoutedEffects == (compute ? 1u : 0u));
        REQUIRE(tel.extractedCpuVfxQuads == (compute ? 0u : 1u));
        if (compute) REQUIRE(WindowsVfxProbe::BurstCount(backend) == 1u && tel.extractedComputeVfxImages == 1u);
        printf("op8 instance=%u cpuQuads=%u computeImages=%u\n", host.receipt.resultHandle.slot,
               tel.extractedCpuVfxQuads, tel.extractedComputeVfxImages);
    }
    if (gpu) {
        uint64_t image = 0, repeat = 0;
        uint32_t bright = 0;
        REQUIRE(Pixels(*gpu, app, image, bright, compute ? 136u : 0u) && image != empty);
        static uint8_t pixels[640u * 384u * 4u];
        OK(gpu->Readback(app.ColorTexture(), {pixels, sizeof(pixels)}));
        const size_t anchor = (192u * 640u + 136u) * 4u;
        const size_t center = (192u * 640u + 320u) * 4u;
        uint32_t changed = 0u;
        for (size_t y = 168u; y < 216u; ++y) {
            for (size_t x = 110u; x < 160u; ++x) {
                if (memcmp(pixels, pixels + (y * 640u + x) * 4u, 4u) != 0) ++changed;
            }
        }
        printf("op8 anchor changed=%u center=%u,%u,%u\n", changed,
               static_cast<unsigned>(pixels[anchor]), static_cast<unsigned>(pixels[anchor + 1u]),
               static_cast<unsigned>(pixels[anchor + 2u]));
        REQUIRE(changed >= 100u);
        if (compat) {
            // The script tint multiplies the default curve's (255,236,96) at age zero.
            REQUIRE(pixels[anchor] == 71u && pixels[anchor + 1u] == 207u && pixels[anchor + 2u] == 95u);
            REQUIRE(pixels[center] == 255u && pixels[center + 1u] == 236u && pixels[center + 2u] == 96u);
        } else {
            REQUIRE(memcmp(pixels, pixels + center, 4u) == 0);
        }
        OK(app.RenderFrame());
        REQUIRE(Pixels(*gpu, app, repeat, bright) && image == repeat);
    }
    if (compat) {
        // Match the default emitter's layer. The newly spawned anchor owns a
        // normal painter group at layer zero, incompatible with transparent depth sorting.
        static constexpr char replacement[] = R"JSON({
            "schema":1,"name":"reload","emitterId":723,"maxParticles":16,"localSpace":false,
            "simMode":"cpu_only","dimensionMode":2,"seed":123,"streamId":1,
            "attributes":["position","velocity","color","age","lifetime","size","rotation","sub_uv"],
            "spawnRate":0,"bursts":[{"time":0,"count":3,"cycles":1,"interval":0.1}],
            "lifetimeMin":1,"lifetimeMax":1,
            "outputs":[{"type":"canvas_quad","canvasTarget":"world","textureKey":"particle","blendMode":"alpha",
                        "sortingLayer":1}]
        })JSON";
        const auto fingerprint = app.ComputeWorldStateHash();
        const auto generation = app.LastVfxRenderStats().activeDeviceGeneration;
        const auto published = app.Snapshot();
        uint64_t before = 0u, after = 0u;
        uint32_t bright = 0u;
        if (gpu) REQUIRE(Pixels(*gpu, app, before, bright));
        app.SetVfxRebuildFaultForTest(true);
        REQUIRE(app.LoadVfxEmitterJson(replacement).Code() == ErrorCode::InternalError);
        REQUIRE(app.ComputeWorldStateHash() == fingerprint && app.Snapshot().vfxStepCount == published.vfxStepCount);
        REQUIRE(app.Snapshot().vfxAliveParticles == published.vfxAliveParticles);
        OK(device.WaitIdle());
        OK(app.RenderFrame());
        REQUIRE(app.LastVfxRenderStats().activeDeviceGeneration == generation);
        REQUIRE(app.LastVfxRenderStats().particlesTraversed == 13u);
        if (gpu) REQUIRE(Pixels(*gpu, app, after, bright) && before == after);
        OK(app.LoadVfxEmitterJson(replacement));
        REQUIRE(app.LastVfxRenderStats().activeDeviceGeneration == generation + 1u);
    }
    host.query = compat ? 1u : 2u;
    OK(device.WaitIdle());
    OK(app.StepFixedTicks(1u));
    REQUIRE(host.receipt.status == ReceiptStatus::Published && host.receipt.opOrdinal == host.receipt.requestId);
    REQUIRE(!QueryRuntimePresentationTelemetry(app).activeReceipts);
    if (compat) {
        OK(device.WaitIdle());
        OK(app.RenderFrame());
        REQUIRE(app.LastVfxRenderStats().particlesTraversed == 3u);
        printf("reload rollback retained=13 retry=3 same_tick=1\n");
    }
    return true;
}

bool Control(Runtime2DApp& app, Host& host, IDevice& device, WindowsVfxBackend& backend, D3D12Device* gpu,
             uint64_t empty, Case test) noexcept {
    using namespace nova::presentation::contract;
    const auto handle = host.receipt.resultHandle;
    uint64_t next = 2u;
    auto send = [&](bool release, bool keepTail, ContractError expected, bool stale = false) noexcept {
        auto& cmd = host.control;
        cmd.opcode = release ? ScriptUnifiedOpCode::PresEffectRelease : ScriptUnifiedOpCode::PresEffectStopEmission;
        cmd.keyA = handle.slot;
        cmd.u32A = handle.playGeneration + (stale ? 1u : 0u);
        cmd.flags = keepTail ? 1u : 0u;
        OK(device.WaitIdle());
        OK(app.StepFixedTicks(1u));
        host.query = next++;
        OK(device.WaitIdle());
        OK(app.StepFixedTicks(1u));
        printf("control release=%u keep=%u stale=%u status=%u error=%u\n", release ? 1u : 0u,
               keepTail ? 1u : 0u, stale ? 1u : 0u, static_cast<unsigned>(host.receipt.status),
               static_cast<unsigned>(host.receipt.errorCode));
        REQUIRE(host.receipt.errorCode == expected);
        REQUIRE(host.receipt.status == (expected == ContractError::Ok ? ReceiptStatus::Published : ReceiptStatus::Failed));
        return true;
    };
    auto advance = [&](uint32_t steps) noexcept {
        while (steps) {
            const uint32_t chunk = steps > 4u ? 4u : steps;
            OK(device.WaitIdle());
            OK(app.AdvanceFrame(static_cast<double>(chunk) / 120.0));
            steps -= chunk;
        }
        return true;
    };
    auto check = [&](bool visible) noexcept {
        OK(device.WaitIdle());
        OK(app.RenderFrame());
        const auto tel = QueryRuntimePresentationTelemetry(app);
        if (gpu) {
            REQUIRE(tel.extractedComputeVfxImages == (visible ? 1u : 0u));
            uint64_t hash = 0u;
            uint32_t bright = 0u;
            REQUIRE(Pixels(*gpu, app, hash, bright));
            REQUIRE((hash != empty) == visible);
        } else {
            REQUIRE(tel.extractedCpuVfxTrails == (visible ? 1u : 0u));
        }
        return true;
    };
    const bool before = test == Case::StopBefore;
    const bool keep = test == Case::StopTail || test == Case::StopCpu;
    REQUIRE(advance(before ? 2u : (test == Case::StopTail ? 60u : 6u)));
    REQUIRE(send(true, false, ContractError::StaleLease, true));
    if (!before) {
        REQUIRE(send(false, !keep, ContractError::UnsupportedPlatform));
        REQUIRE(check(true));
    }
    REQUIRE(send(false, keep, ContractError::Ok));
    if (gpu) {
        OK(app.SetPresentationVfxBackend({}));
        OK(app.SetPresentationVfxBackend(backend.Bind(*gpu)));
    }
    REQUIRE(advance(4u));
    REQUIRE(check(!before));
    if (!before) REQUIRE(send(true, false, ContractError::Ok));
    REQUIRE(send(false, keep, ContractError::NotFound));
    REQUIRE(check(false));
    REQUIRE(Play(app, host, device, next++, true));
    REQUIRE(host.receipt.resultHandle.slot != handle.slot);
    REQUIRE(advance(6u));
    REQUIRE(check(true));
    REQUIRE(send(true, false, ContractError::NotFound));
    REQUIRE(check(true));
    return true;
}

bool ComparePage(WindowsVfxBackend& backend, const vfx::VfxCpuEffectInstance& cpu, uint32_t capacity) noexcept {
    WindowsVfxProbe::Page page{};
    REQUIRE(WindowsVfxProbe::Read(backend, page));
    const auto expected = cpu.NodeTrailPoints(0u);
    printf("history step=%u head=%u gpu=%u cpu=%zu\n", page.lastStep, page.head, page.count, expected.Size());
    REQUIRE(page.lastStep == cpu.CurrentStep() && page.reserved == 0u);
    REQUIRE(page.head < capacity && page.count == expected.Size() && page.count <= capacity);
    for (uint32_t i = 0; i < page.count; ++i) {
        const auto& p = page.points[(page.head + i) % capacity];
        REQUIRE(p.birth == expected[i].birthStep && p.width == expected[i].width);
        REQUIRE(p.x == expected[i].worldPos.x && p.y == expected[i].worldPos.y);
    }
    return true;
}

bool Timed(AllocatorContext alloc, WindowsVfxBackend& backend, Runtime2DApp& app, D3D12Device& gpu,
           Span<const uint8_t> payload, uint64_t empty, Case test) noexcept {
    // The root NEF1 envelope is the first record of this deterministic fixture.
    REQUIRE(payload.Size() >= 16u && memcmp(payload.Data(), "NBL1NEF1", 8u) == 0);
    uint32_t bytes = 0;
    memcpy(&bytes, payload.Data() + 12, 4u);
    REQUIRE(bytes <= payload.Size() - 4u);
    auto plan = vfx::ValidateAndReadNef1Body({payload.Data() + 4u, bytes}, alloc);
    REQUIRE(plan.IsOk());
    vfx::VfxCpuEffectInstance cpu;
    OK(cpu.Initialize(alloc, plan.Value(), 1u, 1u, 1u, vfx::Nef1SimMode::CpuOnly, {}));
    const bool quad = test == Case::TimedQuad;
    const uint32_t capacity = test == Case::TimedRing ? 4u : 32u;
    const uint32_t end = test == Case::TimedTrail ? 74u : 18u;
    uint32_t step = 0u;
    for (;;) {
        const auto tel = QueryRuntimePresentationTelemetry(app);
        REQUIRE(tel.acceptedVfxLocalSteps == step && tel.computeRoutedEffects == 1u && tel.activeCpuVfxEffects == 0u);
        REQUIRE(tel.extractedComputeVfxImages == (step == end ? 0u : 1u));
        if (!quad && step < end) REQUIRE(ComparePage(backend, cpu, capacity));
        if (step == 0 || step == 2 || step == 3 || step == 6 || step == 12 || step == end - 1 ||
            step == end || step == 60 || step == 65) {
            uint64_t first = 0u;
            uint32_t bright = 0;
            REQUIRE(Pixels(gpu, app, first, bright, quad && step >= 3 && step < end ? 320u + step - 3u : 0u));
            const bool visible = step != end &&
                                 (quad ? cpu.GetNodeSnapshot(0).aliveCount != 0 : cpu.NodeTrailPoints(0).Size() >= 2u);
            REQUIRE((first != empty) == visible);
            if (step == 12) {
                if (!quad) {
                    REQUIRE(WindowsVfxProbe::FailNextCandidate(backend));
                    REQUIRE(ComparePage(backend, cpu, capacity));
                }
                OK(app.SetPresentationVfxBackend({}));
                auto legacy = backend.Bind(gpu);
                legacy.supportsTimedTrail = false;
                OK(app.SetPresentationVfxBackend(legacy));
                REQUIRE(app.RenderFrame().IsErr());
                OK(app.SetPresentationVfxBackend(backend.Bind(gpu)));
                OK(app.RenderFrame());
                uint64_t replay = 0;
                REQUIRE(Pixels(gpu, app, replay, bright) && replay == first);
                if (!quad) REQUIRE(ComparePage(backend, cpu, capacity));
            }
        }
        if (step == end) break;
        const uint32_t delta = step == 6u ? 4u : 1u;
        OK(gpu.WaitIdle());
        OK(app.AdvanceFrame(static_cast<double>(delta) / 120.0));
        OK(cpu.AdvanceSteps(delta, {}));
        step += delta;
    }
    return true;
}
// Wrap only the backend API. Every call is forwarded to the real shell backend.
struct CameraProbe final : IReadbackProvider {
    D3D12Device* gpu = nullptr;
    LiveVfxBackend inner{};
    uint32_t prepares = 0, dispatches = 0, retires = 0;
    Result<void> ReadTextureRGBA8(TextureHandle texture, uint32_t, uint32_t, Span<uint8_t> out) noexcept override {
        return gpu->Readback(texture, out);
    }
    LiveVfxBackend Observe(LiveVfxBackend backend) noexcept {
        inner = backend;
        return {this,
            [](void* p, const LiveVfxDispatch& req) noexcept {
                auto& probe = *static_cast<CameraProbe*>(p);
                ++probe.prepares;
                return probe.inner.prepare(probe.inner.context, req);
            },
            [](void* p, const LiveVfxDispatch& req) noexcept {
                auto& probe = *static_cast<CameraProbe*>(p);
                ++probe.dispatches;
                return probe.inner.dispatchDraw(probe.inner.context, req);
            },
            [](void* p, uint64_t id, uint32_t gen) noexcept {
                auto& probe = *static_cast<CameraProbe*>(p);
                ++probe.retires;
                probe.inner.retire(probe.inner.context, id, gen);
            }, backend.supportsTimedTrail};
    }
};

bool CheckCameras(Runtime2DApp& app, IDevice& device, CameraProbe& probe, bool compute) noexcept {
    OK(device.WaitIdle());
    uint32_t targets[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        auto target = CreateRuntimeOffscreenTarget(app, 128u, 128u);
        REQUIRE(target);
        targets[i] = target.Value();
        OffscreenCameraConfig camera{};
        camera.position = Vec2(320.0f + 16.0f * i, 192.0f);
        camera.clearColor = Renderer2D::kMainClearColor;
        camera.renderLivePresentation = i != 2u;
        OK(SetRuntimeOffscreenTargetCamera(app, targets[i], camera));
    }
    const auto before = QueryRuntimePresentationTelemetry(app);
    const auto dispatches = probe.dispatches;
    const auto prepares = probe.prepares;
    const auto retires = probe.retires;
    const auto points = app.LastVfxRenderStats().trailPointsTraversed;
    uint64_t versions[3]{};
    for (uint32_t phase = 0u; phase < 4u; ++phase) {
        OK(device.WaitIdle());
        if (phase == 2u) {
            OK(app.AdvanceFrame(1.0 / 60.0));
        } else {
            OK(app.RenderFrame());
        }
        OK(device.WaitIdle());
        const auto current = QueryRuntimePresentationTelemetry(app);
        const uint32_t moved = phase >= 2u ? 1u : 0u;
        REQUIRE(current.acceptedVfxLocalSteps == before.acceptedVfxLocalSteps + moved * 2u);
        REQUIRE(current.extractedCpuVfxQuads == before.extractedCpuVfxQuads);
        REQUIRE(current.extractedCpuVfxTrails == before.extractedCpuVfxTrails);
        REQUIRE(current.extractedComputeVfxImages == before.extractedComputeVfxImages);
        REQUIRE(current.computeRoutedEffects == before.computeRoutedEffects);
        REQUIRE(probe.prepares == prepares && probe.retires == retires);
        REQUIRE(probe.dispatches == dispatches + (compute ? moved : 0u));
        if (phase <= 1u) REQUIRE(app.LastVfxRenderStats().trailPointsTraversed == points);
        static uint8_t mainFrame[640 * 384 * 4];
        if (probe.gpu) OK(probe.gpu->Readback(app.ColorTexture(), {mainFrame, sizeof(mainFrame)}));
        for (uint32_t i = 0; i < 3; ++i) {
            const auto status = QueryRuntimeOffscreenTargetStatus(app, targets[i]);
            REQUIRE(status);
            const auto& s = status.Value();
            printf("camera=%u phase=%u steps=%llu renders=%u draws=%u dispatchDelta=%u\n",
                   i, phase, current.acceptedVfxLocalSteps, s.renderCount, s.extractedDrawCount,
                   probe.dispatches - dispatches);
            REQUIRE(s.extractedDrawCount == (i == 2u ? 0u : 1u));
            REQUIRE(s.renderCount == (i == 2u ? 1u : 1u + moved));
            if (phase == 0u || (phase == 2u && i != 2u)) REQUIRE(s.contentVersion > versions[i]);
            else REQUIRE(s.contentVersion == versions[i]);
            versions[i] = s.contentVersion;
            if (!probe.gpu) continue;
            static uint8_t cameraFrame[128 * 128 * 4];
            OK(ReadbackRuntimeOffscreenTargetRGBA8(app, targets[i], {cameraFrame, sizeof(cameraFrame)}));
            uint32_t nonClear = 0u, mismatch = 0u;
            for (uint32_t y = 0; y < 128; ++y) {
                for (uint32_t x = 0; x < 128; ++x) {
                    const auto* pixel = cameraFrame + (y * 128 + x) * 4;
                    const auto* reference = i == 2u ? mainFrame : mainFrame + ((128 + y) * 640 + 256 + 16 * i + x) * 4;
                    mismatch += memcmp(pixel, reference, 4) != 0;
                    nonClear += memcmp(pixel, mainFrame, 4) != 0;
                }
            }
            printf("camera=%u nonClear=%u mismatches=%u/16384\n", i, nonClear, mismatch);
            REQUIRE(!mismatch && (i == 2u ? !nonClear : nonClear > 0u));
        }
    }
    // A failed publication must not release the image used by either submitted
    // camera. Retry the identical logical step without a second dispatch.
    for (uint32_t i = 0; i < 2; ++i) {
        OffscreenCameraConfig camera{};
        camera.position = Vec2(320.0f + 16.0f * i, 192.0f);
        camera.clearColor = Renderer2D::kMainClearColor;
        OK(SetRuntimeOffscreenTargetCamera(app, targets[i], camera));
    }
    app.SetOffscreenPublishOrdinalFaultForTest(1u);
    REQUIRE(app.RenderFrame().Code() == ErrorCode::StaleLease);
    app.ClearLastError();
    for (uint32_t i = 0; i < 3; ++i) {
        const auto retained = QueryRuntimeOffscreenTargetStatus(app, targets[i]);
        REQUIRE(retained && retained.Value().contentVersion == versions[i]);
    }
    OK(device.WaitIdle());
    OK(app.RenderFrame());
    for (uint32_t i = 0; i < 3; ++i) {
        const auto retry = QueryRuntimeOffscreenTargetStatus(app, targets[i]);
        REQUIRE(retry && retry.Value().renderCount == (i == 2u ? 1u : 3u));
    }
    REQUIRE(probe.prepares == prepares && probe.retires == retires);
    REQUIRE(probe.dispatches == dispatches + (compute ? 1u : 0u));
    REQUIRE(QueryRuntimePresentationTelemetry(app).acceptedVfxLocalSteps == before.acceptedVfxLocalSteps + 2u);
    if (compute) {
        OK(device.WaitIdle());
        OK(app.SetPresentationVfxBackend({}));
        REQUIRE(probe.retires == retires + 1u);
        REQUIRE(app.RenderFrame().Code() == ErrorCode::UnsupportedPlatform);
        app.ClearLastError();
        REQUIRE(probe.dispatches == dispatches + 1u);
        OK(app.SetPresentationVfxBackend(probe.Observe(probe.inner)));
        OK(app.RenderFrame());
        REQUIRE(probe.prepares == prepares + 1u && probe.dispatches == dispatches + 2u);
    }
    puts("secondary publication rollback and retry preserved the committed VFX step");
    return true;
}

bool Run(AllocatorContext allocator, IDevice* device, D3D12Device* gpu, const char* inputs, const char* shaders,
         Case test, const char* buildId = nullptr) noexcept {
    const bool burst = test == Case::Burst || (test == Case::Auto && gpu != nullptr);
    const bool reject = test == Case::MissingBackend || test == Case::MissingVariant || test == Case::UnsupportedTrail ||
                        test == Case::ForceDisabled || test == Case::ForceWide || test == Case::LegacyForce;
    const bool automatic = test == Case::Auto || test == Case::AutoMissingVariant || test == Case::AutoTrail ||
                           test == Case::AutoDisabled || test == Case::AutoWide || test == Case::LegacyAuto;
    printf("case=%u backend=%s\n", static_cast<unsigned>(test), gpu != nullptr ? "D3D12" : "Null");
    Array<uint8_t> manifest, nvsh, catalog, payload;
    Host host{};
    WindowsVfxBackend backend;
    CameraProbe probe;
    probe.gpu = gpu;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = allocator;
    cfg.device = device;
    cfg.scriptHost = &host;
    if (gpu) cfg.readbackProvider = &probe;
    cfg.gameId = StringView("live_vfx");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.enableCompatibilityEmitter = test == Case::TimedCompat || test == Case::StageDefault;
    cfg.postUpdatePluginContext = &host;
    cfg.postUpdatePluginHook = [](void* context, uint64_t) noexcept -> Result<void> {
        if (static_cast<Host*>(context)->failPost) {
            return Error{ErrorCode::InternalError, "op8", "injected post-update failure"};
        }
        return {};
    };
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    if (gpu != nullptr) {
        cfg.buildId = StringView(buildId);
        cfg.sessionId = 1u;
        REQUIRE(Load(allocator, shaders, "pso_prewarm.json", manifest));
        REQUIRE(Load(allocator, shaders, "shaders.nvsh", nvsh));
        cfg.shaderManifestV2 = manifest.AsSpan();
        cfg.builtinNvsh = nvsh.AsSpan();
    }
    OK(app.Initialize(cfg));
    // Keep the explicit compatibility control alongside the default-off oracle.
    if (test == Case::TimedCompat) {
        OK(app.SetActiveVfxPositionForTest(-4096.0f, -4096.0f));
        test = Case::TimedQuad;
    }
    if (gpu != nullptr && test != Case::MissingBackend) {
        auto consumer = probe.Observe(backend.Bind(*gpu));
        if (test == Case::LegacyAuto || test == Case::LegacyForce) consumer.supportsTimedTrail = false;
        OK(app.SetPresentationVfxBackend(consumer));
    }
    LiveVfxBackend malformed{};
    malformed.context = &host;
    REQUIRE(app.SetPresentationVfxBackend(malformed).IsErr());
    REQUIRE(Load(allocator, inputs, "catalog.npac", catalog));
    REQUIRE(Load(allocator, inputs, "payloads.nbl", payload));
    PresentationAutoMountRequest req{};
    req.catalogBytes = catalog.AsSpan();
    req.payloadBytes = payload.AsSpan();
    req.enableCompute = test != Case::AutoDisabled && test != Case::ForceDisabled;
    req.defaultEffectMode = automatic ? PresentationEffectMode::Auto :
                            (test == Case::Cpu || test == Case::Trail || test == Case::StopCpu ||
                             test == Case::StageCpu || test == Case::StageDefault ? PresentationEffectMode::CpuOnly
                                                                      : PresentationEffectMode::ForceGpu);
    OK(app.AutoMountPresentationPackage(req));
    uint64_t empty = 0u;
    uint32_t clearBright = 0u;
    if (gpu != nullptr) {
        OK(app.RenderFrame());
        REQUIRE(Pixels(*gpu, app, empty, clearBright));
    }
    if (test == Case::StageCpu || test == Case::StageGpu || test == Case::StageDefault) {
        REQUIRE(Events(app, host, *device, backend, gpu, test, empty));
        OK(device->WaitIdle());
        OK(app.SetPresentationVfxBackend({}));
        backend.Shutdown();
        app.Shutdown();
        OK(device->WaitIdle());
        return true;
    }
    REQUIRE(Play(app, host, *device, 1u, !reject));
    auto tel = QueryRuntimePresentationTelemetry(app);
    REQUIRE(tel.computeRejectedForceGpuCount == (reject ? 1u : 0u));
    if (test == Case::TimedQuad || test == Case::TimedTrail || test == Case::TimedRing || test >= Case::StopBefore) {
        OK(device->WaitIdle());
        OK(app.RenderFrame());
        if (test >= Case::StopBefore) {
            REQUIRE(Control(app, host, *device, backend, gpu, empty, test));
        } else {
            REQUIRE(Timed(allocator, backend, app, *gpu, payload.AsSpan(), empty, test));
        }
        OK(device->WaitIdle());
        OK(app.SetPresentationVfxBackend({}));
        backend.Shutdown();
        app.Shutdown();
        OK(device->WaitIdle());
        return true;
    }
    if (reject) {
        REQUIRE(tel.activeCpuVfxEffects == 0u && tel.computeRoutedEffects == 0u);
        req.mountCatalog = false;
        req.defaultEffectMode = PresentationEffectMode::CpuOnly;
        OK(app.AutoMountPresentationPackage(req));
        REQUIRE(Play(app, host, *device, 2u, true));
    }
    for (uint32_t i = 0u; i < 6u; ++i) {
        OK(device->WaitIdle());
        OK(app.AdvanceFrame(1.0 / 60.0));
    }
    tel = QueryRuntimePresentationTelemetry(app);
    printf("compute=%u images=%u cpu=%u trails=%u quads=%u\n", tel.computeRoutedEffects,
           tel.extractedComputeVfxImages, tel.activeCpuVfxEffects, tel.extractedCpuVfxTrails, tel.extractedCpuVfxQuads);
    REQUIRE(tel.computeRoutedEffects == (burst ? 1u : 0u));
    REQUIRE(tel.acceptedVfxLocalSteps == 12u && tel.pendingVfxLocalSteps == 0u && tel.rejectedVfxAdvances == 0u);
    REQUIRE(tel.extractedComputeVfxImages == (burst ? 1u : 0u));
    REQUIRE(tel.activeCpuVfxEffects == (burst ? 0u : 1u));
    if (test == Case::Trail || test == Case::UnsupportedTrail || test == Case::AutoTrail ||
        test == Case::LegacyAuto || test == Case::LegacyForce) {
        REQUIRE(tel.extractedCpuVfxTrails == 1u && tel.extractedCpuVfxQuads == 0u);
    } else if (!burst) {
        REQUIRE(tel.extractedCpuVfxQuads == 1u);
    }
    if (gpu != nullptr && (burst || test == Case::Trail)) {
        uint64_t first = 0u, repeat = 0u, moved = 0u;
        uint32_t bright = 0u;
        REQUIRE(Pixels(*gpu, app, first, bright, burst ? 332u : 0u));
        REQUIRE(first != empty);
        if (burst) REQUIRE(bright > clearBright);
        OK(app.RenderFrame());
        REQUIRE(Pixels(*gpu, app, repeat, bright));
        REQUIRE(repeat == first);
        if (burst) {
            OK(app.SetPresentationVfxBackend({}));
            REQUIRE(app.RenderFrame().IsErr());
            OK(app.SetPresentationVfxBackend(probe.Observe(backend.Bind(*gpu))));
            OK(app.RenderFrame());
            REQUIRE(Pixels(*gpu, app, repeat, bright));
            REQUIRE(repeat == first);
        }
        OK(app.AdvanceFrame(1.0 / 60.0));
        REQUIRE(Pixels(*gpu, app, moved, bright, burst ? 334u : 0u));
        REQUIRE(moved != first);
    }
    if (test == Case::Cpu || test == Case::Trail || test == Case::Burst) {
        REQUIRE(CheckCameras(app, *device, probe, test == Case::Burst));
    }
    OK(device->WaitIdle());
    OK(app.SetPresentationVfxBackend({}));
    backend.Shutdown();
    app.Shutdown();
    OK(device->WaitIdle());
    return true;
}
} // namespace

bool RuntimeOverrideBridgeSmoke(AllocatorContext allocator) noexcept {
    VfxRuntimeOverrideTable table;
    OK(table.Initialize(allocator, 8u));
    VfxRuntimeParamOverride ov{};
    ov.instanceId = 11u;
    ov.playGeneration = 2u;
    ov.emitterIndex = 0u;
    ov.tintColorRGBA = 0x80C08040u;
    ov.emissionRateScale = 1.5f;
    ov.uniformScale = 2.0f;
    ov.simSpace = VfxSimSpaceOverride::ForceLocal;
    ov.stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    ov.stretch.velocityStretchScale = 0.25f;
    OK(table.StageOverride(ov));
    OK(table.StageExplicitBurst(11u, 2u, 0u, 4u));
    table.RollbackStaged();
    REQUIRE(table.CommittedCount() == 0u && table.CommitRevision() == 0u);
    OK(table.StageOverride(ov));
    OK(table.StageExplicitBurst(11u, 2u, 0u, 4u));
    const auto committed = table.CommitStaged();
    OK(committed);
    REQUIRE(committed.Value() == 1u && table.CommitRevision() == 1u);
    const VfxRuntimeParamOverride* found = table.FindCommitted(11u, 2u, 0u);
    REQUIRE(found != nullptr && found->tintColorRGBA == 0x80C08040u && found->uniformScale == 2.0f &&
            found->simSpace == VfxSimSpaceOverride::ForceLocal);
    REQUIRE(table.ConsumeExplicitBurst(11u, 2u, 0u) == 4u && table.ConsumeExplicitBurst(11u, 2u, 0u) == 0u);
    table.RemoveInstance(11u, 2u);
    REQUIRE(table.CommittedCount() == 0u);
    puts("runtime VFX override bridge smoke passed");
    return true;
}

int main(int argc, char** argv) {
    if (argc != 4 && argc != 6 && argc != 7 && argc != 10) return 2;
    HeapAllocator heap;
    auto alloc = heap.Context();
    if (!CandidateSpawn(alloc) || !BurstStyle(alloc) || !RuntimeOverrideBridgeSmoke(alloc)) return 1;
    if (argc == 4) {
        if (!CheckSharedLeases(alloc, argv[1])) return 1;
        if (!CheckPlayOptions(alloc, argv[1])) return 1;
        DeviceDesc desc{};
        desc.backend = BackendType::Null;
        desc.uploadRingBytes = 4u * 1024u * 1024u;
        auto dev = NullDevice::Create(alloc, desc);
        if (dev.IsErr()) return 1;
        for (Case test : {Case::Cpu, Case::Auto, Case::MissingBackend, Case::Trail, Case::AutoDisabled,
                          Case::ForceDisabled, Case::StopCpu, Case::StageCpu, Case::StageDefault}) {
            const char* input = (test == Case::Trail || test == Case::StopCpu) ? argv[2] : argv[1];
            if (!Run(alloc, dev.Value().Get(), nullptr, input, nullptr, test)) return 1;
        }
        puts("PASS Runtime2D script receipts and CPU trails (Null)");
        return 0;
    }
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"NovaEngine VFX", WS_POPUP, 0, 0, 640, 384,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return 1;
    D3D12Surface surface(hwnd);
    D3D12Diagnostics diag{};
    bool passed = true;
    {
        D3D12Device device(alloc);
        passed = device.Open(surface, diag, true).IsOk();
        for (Case test : {Case::Burst, Case::Auto, Case::Cpu, Case::MissingBackend, Case::MissingVariant,
                          Case::UnsupportedTrail, Case::Trail, Case::AutoMissingVariant, Case::AutoTrail,
                          Case::AutoDisabled, Case::ForceDisabled, Case::AutoWide, Case::ForceWide,
                          Case::TimedQuad, Case::TimedTrail, Case::TimedRing, Case::LegacyAuto, Case::LegacyForce,
                          Case::StopBefore, Case::StopLive, Case::StopTail, Case::StageCpu, Case::StageGpu,
                          Case::StageDefault, Case::TimedCompat}) {
            const char* input = argv[1];
            if (test == Case::Trail || test == Case::UnsupportedTrail || test == Case::AutoTrail) input = argv[2];
            if (test == Case::MissingVariant || test == Case::AutoMissingVariant) input = argv[3];
            if (test == Case::AutoWide || test == Case::ForceWide) {
                if (argc < 7) continue;
                input = argv[6];
            }
            if ((test >= Case::TimedQuad && test < Case::StageCpu) || test == Case::TimedCompat) {
                if (argc < 10) continue;
                input = argv[8];
                if (test == Case::TimedQuad || test == Case::StopBefore || test == Case::TimedCompat) input = argv[7];
                if (test == Case::TimedRing || test == Case::StopLive) input = argv[9];
            }
            if (!passed || !Run(alloc, &device, &device, input, argv[4], test, argv[5])) {
                passed = false;
                break;
            }
        }
    }
    DestroyWindow(hwnd);
    printf("device=%s vendor=%x id=%x validation=%u errors=%u warnings=%u leaks=%u\n", diag.adapter, diag.vendorId,
           diag.deviceId, diag.validation ? 1u : 0u, diag.errors, diag.warnings, diag.liveLeaks);
    return passed && diag.errors == 0u && diag.warnings == 0u && diag.liveLeaks == 0u ? 0 : 1;
}
