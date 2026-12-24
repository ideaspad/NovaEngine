// P23: formal catalog -> script receipts -> world and RmlUi mesh consumers.
// The NullDevice validates the host and RHI command path, not final hardware pixels.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "runtime_spine_fixture.hpp"
#include "script_world_api.hpp"
#include "world/entity.hpp"

#if defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME && !defined(NOVA_SPINE_D3D12) && !defined(NOVA_SPINE_SCRIPT)
#include "data/nef1_format.hpp"
#include "graphics2d.hpp"
#include "presentation/presentation_scene.hpp"
#include "presentation/spine/runtime_spine.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"
#endif

#if defined(NOVA_SPINE_SCRIPT)
#include "script_host_2d.hpp"
#endif
#if defined(NOVA_SPINE_D3D12)
#include "../spine_d3d12/spine_pixel_probe.hpp"
#endif

namespace {
using namespace nova;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;
namespace pc = nova::presentation::contract;

#if defined(NOVA_SPINE_SCRIPT)
const char* package = nullptr;

bool LoadFile(const char* name, Array<uint8_t>& data) noexcept {
    char path[1024]{};
    const int length = std::snprintf(path, sizeof(path), "%s/%s", package, name);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(path))
        return false;
    FILE* file = nullptr;
    if (fopen_s(&file, path, "rb") != 0 || !file)
        return false;
    const long size = std::fseek(file, 0, SEEK_END) == 0 ? std::ftell(file) : -1L;
    std::rewind(file);
    bool ok = size > 0 && size <= 256 * 1024 * 1024 && data.Reserve(static_cast<size_t>(size));
    for (long i = 0; i < size && ok; ++i)
        ok = data.TryPushBack(0u);
    if (ok)
        ok = std::fread(data.Data(), 1u, data.Size(), file) == data.Size();
    std::fclose(file);
    return ok;
}

// The command producer and receipt acknowledgement are daScript. Observe receipts
// immediately before the script consumes them to verify their full generation and error.
class SpineHost final : public IScriptHost2D {
public:
    DasScriptHost2D das;
    Result<void> LoadSource(StringView name, StringView src) noexcept override { return das.LoadSource(name, src); }
    Result<void> TryReload(StringView name, StringView src) noexcept override { return das.TryReload(name, src); }
    Result<void> Step(const ScriptTickInput& i, ScriptTickOutput& o) noexcept override { return das.Step(i, o); }
    Result<void> ExportState(Span<ScriptFieldKV> fields, uint32_t& count) const noexcept override {
        return das.ExportState(fields, count);
    }
    Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override { return das.ImportState(fields); }
    Result<void> Reset() noexcept override { return das.Reset(); }
    uint32_t CurrentVersion() const noexcept override { return das.CurrentVersion(); }
    uint32_t BindingFailureCount() const noexcept override { return das.BindingFailureCount(); }
    uint64_t BoundTypeGuid() const noexcept override { return das.BoundTypeGuid(); }
    bool SupportsWorldContext() const noexcept override { return das.SupportsWorldContext(); }
    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override { return das.ResetWorld(world); }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (step == 1u) {
            for (uint32_t i = 0; i < 6u; ++i) {
                const auto receipt = world.QueryPresentationReceipt(i + 1u);
                if (receipt.IsErr()) return receipt.GetError();
                results[i] = receipt.Value();
            }
        }
        ++step;
        return das.StepWorld(world);
    }
    uint32_t step = 0u;
    pc::CommandReceipt results[6]{};
};
#endif

#define REQUIRE(expr)                                                                                                  \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr);                                                    \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

template <typename T>
bool Checked(const Result<T>& result) noexcept {
    if (result.IsOk())
        return true;
    const auto& e = result.GetError();
    std::fprintf(stderr, "code=%u pos=%u %.*s\n", static_cast<unsigned>(e.code), e.position,
                 static_cast<int>(e.message.Size()), e.message.Data() ? e.message.Data() : "");
    return false;
}

#if !defined(NOVA_SPINE_SCRIPT)
class SpineHost final : public IScriptHost2D {
public:
    Result<void> LoadSource(StringView, StringView) noexcept override {
        return {};
    }
    Result<void> TryReload(StringView, StringView) noexcept override {
        return {};
    }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override {
        return {};
    }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& n) const noexcept override {
        n = 0u;
        return {};
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override {
        return {};
    }
    Result<void> Reset() noexcept override {
        return {};
    }
    uint32_t CurrentVersion() const noexcept override {
        return 1u;
    }
    uint32_t BindingFailureCount() const noexcept override {
        return 0u;
    }
    uint64_t BoundTypeGuid() const noexcept override {
        return UINT64_C(0x5032335350494e45);
    }
    bool SupportsWorldContext() const noexcept override {
        return true;
    }
    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        if (!playAtReset) return {};
        ++resets;
        const auto actor = SpawnPlayingActor(world, 99u);
        if (actor.IsErr()) return actor.GetError();
        if (insertWeapon) return StageWeapon(world, actor.Value());
        return {};
    }

    static Result<uint32_t> SpawnPlayingActor(IScriptWorldContext& world, uint64_t id) noexcept {
        ScriptPresentationCmd cmd{};
        cmd.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
        cmd.assetGuid = 0x23u;
        cmd.uuidHigh = 5u;
        cmd.uuidLow = id;
        cmd.f0 = 200.0f;
        cmd.f1 = 64.0f;
        cmd.f2 = cmd.f3 = 1.0f;
        const auto spawn = world.StagePresentationCommand(cmd);
        if (!spawn) return spawn.GetError();
        cmd = {};
        cmd.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
        cmd.targetLocalRef = spawn.Value();
        cmd.keyB = 4u;
        const auto play = world.StagePresentationCommand(cmd);
        if (!play) return play.GetError();
        return spawn.Value();
    }

    bool insertWeapon = false;
    bool enableWeaponVfx = false;
    uint32_t insertionReceipts = 0u;
    Result<void> StageWeapon(IScriptWorldContext& world, uint32_t actor) noexcept {
        ScriptPresentationCmd cmd{};
        cmd.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
        cmd.assetGuid = 0x23u;
        cmd.uuidHigh = 6u;
        cmd.uuidLow = 199u;
        cmd.f0 = 216.0f;
        cmd.f1 = 51.0f;
        cmd.f2 = cmd.f3 = 1.0f;
        const auto blade = world.StagePresentationCommand(cmd);
        if (!blade) return blade.GetError();
        cmd = {};
        cmd.opcode = ScriptUnifiedOpCode::PresSpriteBind;
        cmd.assetGuid = 0x21u;
        cmd.targetLocalRef = blade.Value();
        cmd.keyA = 1u;
        ScriptPresentationCmd oversized = cmd;
        oversized.f2 = 1.0e38f; // finite scale, but outside world space at the page corners
        auto submit = world.StagePresentationCommand(oversized);
        if (!submit) return submit.GetError();
        submit = world.StagePresentationCommand(cmd);
        if (!submit) return submit.GetError();
        const auto attach = [&](uint32_t target) noexcept {
            ScriptPresentationCmd insert{};
            insert.opcode = ScriptUnifiedOpCode::PresOrderInsertAtSlot;
            insert.targetLocalRef = target;
            insert.secondaryLocalRef = actor;
            insert.keyA = 30u;
            return world.StagePresentationCommand(insert);
        };
        submit = attach(blade.Value()); // no split yet
        if (!submit) return submit.GetError();
        cmd = {};
        cmd.opcode = ScriptUnifiedOpCode::PresSpineSplitSlot;
        cmd.targetLocalRef = actor;
        cmd.keyA = 30u;
        cmd.i32A = -1;
        submit = world.StagePresentationCommand(cmd);
        if (!submit) return submit.GetError();
        submit = attach(blade.Value());
        if (!submit) return submit.GetError();
        submit = attach(blade.Value()); // duplicate, original must stay bound
        if (!submit) return submit.GetError();
        submit = world.StagePresentationCommand(oversized); // failed rebind keeps the valid insertion
        if (!submit) return submit.GetError();
        insertionReceipts = 10u;
        if (!enableWeaponVfx) return {};
        cmd = {};
        cmd.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
        cmd.targetLocalRef = actor;
        cmd.keyA = 2u;
        submit = world.StagePresentationCommand(cmd);
        if (!submit) return submit.GetError();
        cmd.opcode = ScriptUnifiedOpCode::PresEffectPlay;
        cmd.assetGuid = UINT64_C(0xab00000000000001);
        cmd.u32A = static_cast<uint32_t>(pc::ClockDomain::VisualFrame);
        cmd.f0 = 3.0f;
        cmd.f1 = 4.0f;
        cmd.f2 = 1.0f;
        cmd.u32B = 1u;
        const auto fx = world.StagePresentationCommand(cmd);
        if (!fx) return fx.GetError();
        submit = attach(fx.Value());
        if (!submit) return submit.GetError();
        cmd = {};
        cmd.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
        cmd.targetLocalRef = actor;
        cmd.keyA = 999u;
        submit = world.StagePresentationCommand(cmd);
        if (!submit) {
            return submit.GetError();
        }
        insertionReceipts = 14u;
        return {};
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (previewBind || previewUnbind) {
            ScriptPresentationCmd cmd{};
            if (previewBind) {
                const auto spawn = SpawnPlayingActor(world, nextPreviewEntity++);
                if (!spawn) return spawn.GetError();
                cmd.targetLocalRef = spawn.Value();
            }
            cmd.opcode = previewBind ? ScriptUnifiedOpCode::PresUiBindVisual : ScriptUnifiedOpCode::PresUiUnbind;
            cmd.flags = 1u;
            cmd.keyA = UINT64_C(0x1000001f5);
            cmd.keyB = previewSlot;
            const auto bind = world.StagePresentationCommand(cmd);
            if (!bind) return bind.GetError();
            previewPending = previewBind ? 3u : 1u;
            previewBind = previewUnbind = false;
            return {};
        }
        if (previewPending != 0u) {
            for (uint32_t i = 0u; i < previewPending; ++i) {
                const auto result = world.QueryPresentationReceipt(nextPreviewReceipt);
                if (!result) return result.GetError();
                results[i] = result.Value();
                const auto ack = world.AcknowledgePresentationReceipt(nextPreviewReceipt++);
                if (!ack) return ack.GetError();
            }
            previewPending = 0u;
            return {};
        }
        if (!playAtReset && step == 0u) {
            ScriptPresentationCmd cmd{};
            cmd.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
            cmd.assetGuid = 0x23u;
            cmd.uuidHigh = 5u;
            cmd.uuidLow = 99u;
            cmd.f0 = 200.0f;
            cmd.f1 = 64.0f;
            cmd.f2 = cmd.f3 = 1.0f;
            const auto spawn = world.StagePresentationCommand(cmd);
            if (spawn.IsErr())
                return spawn.GetError();
            cmd = {};
            cmd.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
            cmd.targetLocalRef = spawn.Value();
            cmd.keyB = 99u; // undeclared animation fails, valid replay on the same actor must work
            auto attempt = world.StagePresentationCommand(cmd);
            if (attempt.IsErr())
                return attempt.GetError();
            cmd.keyB = 4u;
            cmd.flags = 1u;
            attempt = world.StagePresentationCommand(cmd);
            if (attempt.IsErr())
                return attempt.GetError();
            cmd = {};
            cmd.targetLocalRef = spawn.Value();
            cmd.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
            cmd.keyB = 1u;
            attempt = world.StagePresentationCommand(cmd);
            if (attempt.IsErr())
                return attempt.GetError();
            cmd = {};
            cmd.targetLocalRef = spawn.Value();
            cmd.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
            cmd.keyA = 2u;
            attempt = world.StagePresentationCommand(cmd);
            if (attempt.IsErr())
                return attempt.GetError();
            cmd.opcode = ScriptUnifiedOpCode::PresSpineSplitSlot;
            cmd.keyA = 30u;
            cmd.i32A = 1;
            attempt = world.StagePresentationCommand(cmd);
            if (attempt.IsErr())
                return attempt.GetError();
        } else if (step == (playAtReset ? 0u : 1u)) {
            for (uint32_t i = 0u; i < (insertWeapon ? insertionReceipts : playAtReset ? 2u : 6u); ++i) {
                const auto receipt = world.QueryPresentationReceipt(i + 1u);
                if (receipt.IsErr())
                    return receipt.GetError();
                results[i] = receipt.Value();
                const auto ack = world.AcknowledgePresentationReceipt(i + 1u);
                if (ack.IsErr())
                    return ack.GetError();
            }
        }
        ++step;
        return {};
    }
    uint32_t step = 0u;
    bool playAtReset = false;
    uint32_t resets = 0u;
    bool previewBind = false;
    bool previewUnbind = false;
    uint32_t previewPending = 0u;
    uint64_t nextPreviewReceipt = 7u;
    uint64_t nextPreviewEntity = 100u;
    uint64_t previewSlot = UINT64_C(0x200000258);
    pc::CommandReceipt results[14]{};
};

#endif
struct Validator {
    bool allow = false;
    uint32_t calls = 0u;

    static Result<void> Check(void* context, uint16_t version, Span<const uint8_t> bytes) noexcept {
        auto& self = *static_cast<Validator*>(context);
        ++self.calls;
        if (!self.allow || version != 1u || bytes.IsEmpty())
            return Error{ErrorCode::IncompatibleContent, {}, {}, 0u};
        return {};
    }
};

#if defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
// Each fixture page has one public NRG1 texture and two private Spine uploads
// (premultiplied and dark tint). Device recovery must retain their ownership.
bool CheckPageIsolation(Runtime2DApp& app) noexcept {
    const auto* renderer = app.Renderer();
    REQUIRE(renderer && renderer->ProjectTextureCount() == 6u);
    uint32_t publicMask = 0u;
    uint32_t privateCount = 0u;
    for (uint32_t i = 0u; i < 6u; ++i) {
        uint64_t id = 0u;
        uint32_t width = 0u, height = 0u;
        rhi::TextureHandle texture{};
        REQUIRE(renderer->ProjectTextureAt(i, id, width, height, texture));
        REQUIRE(id != 0u && texture.IsValid() && width == 256u && height == 256u);
        const bool isPublic = id == 0x21u || id == 0x22u;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        ProjectTextureSnapshot snapshot{};
        REQUIRE(app.InspectProjectTexture(id, 0u, snapshot) == isPublic);
        if (isPublic) REQUIRE(snapshot.texture == texture && snapshot.deviceEpoch != 0u);
#endif
        if (isPublic) {
            publicMask |= id == 0x21u ? 1u : 2u;
            continue;
        }
        ++privateCount;
        const uint8_t pixel[4] = {255u, 0u, 0u, 255u};
        REQUIRE(app.RegisterProjectTextureRGBA8(id, 1u, 1u, {pixel, sizeof(pixel)}).IsErr());
        REQUIRE(app.UnregisterProjectTexture(id).IsErr());
        REQUIRE(renderer->ResolveProjectTexture(id) == texture);
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        REQUIRE(!app.InspectProjectTexture(id, 0u, snapshot));
#endif
    }
    REQUIRE(publicMask == 3u && privateCount == 4u && renderer->ProjectTextureCount() == 6u);
    std::puts("PASS Spine private page isolation: two public textures, four protected uploads");
    return true;
}

#if !defined(NOVA_SPINE_D3D12) && !defined(NOVA_SPINE_SCRIPT)
bool CheckSpineInsertion(AllocatorContext allocator, const char* catalog, const char* blob) noexcept {
    Array<uint8_t> npac(allocator), payload(allocator);
    const bool withEffect = catalog && blob;
    if (withEffect) {
        const auto read = [](const char* filename, Array<uint8_t>& dst) noexcept {
            FILE* file = nullptr;
#if defined(_MSC_VER)
            if (fopen_s(&file, filename, "rb") != 0) return false;
#else
            file = std::fopen(filename, "rb");
#endif
            if (!file) return false;
            const long len = std::fseek(file, 0, SEEK_END) == 0 ? std::ftell(file) : -1L;
            std::rewind(file);
            bool ok = len > 0 && len <= 256 * 1024 * 1024 && dst.Reserve(static_cast<size_t>(len));
            for (long i = 0; ok && i < len; ++i) ok = dst.TryPushBack(0u);
            if (ok) ok = std::fread(dst.Data(), 1u, dst.Size(), file) == dst.Size();
            std::fclose(file);
            return ok;
        };
        REQUIRE(read(catalog, npac) && read(blob, payload));
    } else {
        REQUIRE(runtime_spine_fixture::Build(allocator, npac, payload));
    }
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = rhi::NullDevice::Create(allocator, desc);
    REQUIRE(created.IsOk());
    SpineHost host;
    host.playAtReset = true;
    host.insertWeapon = true;
    host.enableWeaponVfx = withEffect;
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = allocator;
    cfg.device = created.Value().Get();
    cfg.scriptHost = &host;
    cfg.gameId = StringView("initial_spine");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    PresentationAutoMountRequest request{};
    request.catalogBytes = npac.AsSpan();
    request.payloadBytes = payload.AsSpan();
    request.enableSpine = true;
    request.requireOfficialSpineVendor = true;
    request.autoDiscoverProjectMaterials = false;
    const auto mount = [](void* context, Runtime2DApp& target) noexcept {
        return target.AutoMountPresentationPackage(*static_cast<const PresentationAutoMountRequest*>(context));
    };
    REQUIRE(Checked(app.InitializeWithPackage(cfg, mount, &request)));
    REQUIRE(Checked(app.StepFixedTicks(1u)));
    for (uint32_t i = 0; i < host.insertionReceipts; ++i) {
        const auto& receipt = host.results[i];
        REQUIRE(receipt.IsConsistent());
        if (i == 3u || i == 9u) {
            REQUIRE(receipt.status == pc::ReceiptStatus::Failed);
            REQUIRE(receipt.errorCode == pc::ContractError::InvalidArgument);
        } else if (i == 13u) {
            REQUIRE(receipt.status == pc::ReceiptStatus::Failed);
            REQUIRE(receipt.errorCode == pc::ContractError::NotFound);
            REQUIRE(!receipt.resultHandle.IsValid());
        } else if (i == 5u || i == 8u) {
            REQUIRE(receipt.status == pc::ReceiptStatus::Failed);
            REQUIRE(receipt.errorCode == (i == 5u ? pc::ContractError::MissingDependency
                                                  : pc::ContractError::AlreadyExists));
        } else {
            REQUIRE(receipt.status == pc::ReceiptStatus::Published);
        }
    }
    REQUIRE(Checked(cfg.device->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto first = QueryRuntimePresentationTelemetry(app);
    REQUIRE(first.spineWorldDraws == (withEffect ? 8u : 7u));
    REQUIRE(first.extractedSpriteItems == 0u && first.activeReceipts == 0u);
    REQUIRE(first.extractedCpuVfxQuads == (withEffect ? 1u : 0u));
    REQUIRE(Checked(cfg.device->WaitIdle()));
    REQUIRE(Checked(app.RenderFrame()));
    const auto again = QueryRuntimePresentationTelemetry(app);
    REQUIRE(again.spinePoseEvaluations == first.spinePoseEvaluations && again.spineWorldDraws == first.spineWorldDraws);
    REQUIRE(again.acceptedVfxLocalSteps == first.acceptedVfxLocalSteps && again.extractedSpriteItems == 0u);
    REQUIRE(again.extractedCpuVfxQuads == first.extractedCpuVfxQuads);
    std::printf("PASS explicit slot insertion draws=%u quads=%u\n", first.spineWorldDraws, first.extractedCpuVfxQuads);
    app.Shutdown();
    return true;
}

bool CheckInitialSpinePose(AllocatorContext allocator, bool enableUi) noexcept {
    Array<uint8_t> npac(allocator), payload(allocator);
    REQUIRE(runtime_spine_fixture::Build(allocator, npac, payload));
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = rhi::NullDevice::Create(allocator, desc);
    REQUIRE(created.IsOk());
    SpineHost host;
    host.playAtReset = true;
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = allocator;
    cfg.device = created.Value().Get();
    cfg.scriptHost = &host;
    cfg.gameId = StringView("initial_spine");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = enableUi;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    PresentationAutoMountRequest request{};
    request.catalogBytes = npac.AsSpan();
    request.payloadBytes = payload.AsSpan();
    request.enableSpine = true;
    request.requireOfficialSpineVendor = true;
    request.autoDiscoverProjectMaterials = false;
    const auto mount = [](void* context, Runtime2DApp& target) noexcept {
        return target.AutoMountPresentationPackage(*static_cast<const PresentationAutoMountRequest*>(context));
    };
    REQUIRE(Checked(app.InitializeWithPackage(cfg, mount, &request)));
    const auto atRest = [&]() noexcept {
        const auto t = QueryRuntimePresentationTelemetry(app);
        const auto clock = app.CurrentClockState();
        REQUIRE(host.resets == 1u && host.step == 0u && app.Snapshot().simTick == 0u);
        REQUIRE(app.CommittedStepCount() == 0u && clock.visualDt == 0.0f && clock.uiUnscaledDt == 0.0f);
        REQUIRE(t.presentationUpdateSeq == 1u && t.worldVisualAdvances == 0u && t.uiUnscaledAdvances == 0u);
        REQUIRE(t.spinePoseEvaluations == 1u && t.activeReceipts == 2u && t.presentationSceneNodeCount == 1u);
        return true;
    };
    REQUIRE(atRest());
    REQUIRE(app.UiWindowStackDepth() == 0u);
    for (uint32_t i = 0u; i < 2u; ++i) {
        REQUIRE(Checked(cfg.device->WaitIdle()));
        REQUIRE(Checked(app.RenderFrame()));
        REQUIRE(atRest());
        REQUIRE(QueryRuntimePresentationTelemetry(app).spineWorldDraws == 6u);
        REQUIRE(app.LastExtractedSnapshot().extractedUiDrawCount == 0u);
        REQUIRE(app.Snapshot().uiDrawCommands == 0u);
    }
    if (enableUi) {
        // One opaque rectangle. Both UI counters must exclude all six world meshes.
        constexpr const char* overlay =
            "<rml><head><title>Overlay</title></head><body style='width:640px;height:384px;'>"
            "<div style='display:block;width:32px;height:32px;background-color:#ff6600;'></div>"
            "</body></rml>";
        REQUIRE(Checked(app.PushUiWindow("overlay", overlay, UiLayerMode::Overlay)));
        REQUIRE(app.UiWindowStackDepth() == 1u);
        uint32_t previous = 0u;
        for (uint32_t i = 0u; i < 2u; ++i) {
            REQUIRE(Checked(cfg.device->WaitIdle()));
            REQUIRE(Checked(app.RenderFrame()));
            REQUIRE(atRest());
            REQUIRE(QueryRuntimePresentationTelemetry(app).spineWorldDraws == 6u);
            const auto extracted = app.LastExtractedSnapshot().extractedUiDrawCount;
            REQUIRE(extracted > 0u && extracted < 6u);
            REQUIRE(app.Snapshot().uiDrawCommands == extracted);
            REQUIRE(i == 0u || previous == extracted);
            previous = extracted;
        }
        std::printf("PASS Spine initial UI draw isolation: empty=0 overlay=%u world=6\n", previous);
    }
    REQUIRE(Checked(cfg.device->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto advanced = QueryRuntimePresentationTelemetry(app);
    REQUIRE(host.resets == 1u && host.step == 1u && app.Snapshot().simTick == 1u);
    REQUIRE(app.CurrentClockState().visualDt > 0.0f && advanced.worldVisualAdvances == 1u);
    REQUIRE(advanced.presentationUpdateSeq == 2u && advanced.spinePoseEvaluations == 2u);
    REQUIRE(advanced.spineWorldDraws == 6u && advanced.presentationSceneNodeCount == 1u);
    REQUIRE(advanced.activeReceipts == 0u);
    for (uint32_t i = 0u; i < 2u; ++i)
        REQUIRE(host.results[i].IsConsistent() && host.results[i].status == pc::ReceiptStatus::Published);
    REQUIRE(host.results[0].resultHandle.kind == pc::ObjectKind::Entity);
    REQUIRE(host.results[1].resultHandle.kind == pc::ObjectKind::SpineInstance);
    REQUIRE(Checked(cfg.device->WaitIdle()));
    const auto oldWorld = app.ActiveWorldKey();
    REQUIRE(oldWorld != 0u);
    REQUIRE(Checked(app.Restart()));
    const auto newWorld = app.ActiveWorldKey();
    REQUIRE(newWorld != 0u && newWorld != oldWorld);
    // A new world resets the update sequence. The mounted bridge retains its
    // cumulative pose count across ClearActors, including this new first pose.
    const auto restarted = [&]() noexcept {
        const auto t = QueryRuntimePresentationTelemetry(app);
        REQUIRE(app.ActiveWorldKey() == newWorld && app.Snapshot().simTick == 0u);
        REQUIRE(host.resets == 2u && host.step == 1u);
        REQUIRE(t.presentationUpdateSeq == 1u && t.spinePoseEvaluations == advanced.spinePoseEvaluations + 1u);
        REQUIRE(t.activeReceipts == 2u && t.presentationSceneNodeCount == 1u);
        return true;
    };
    REQUIRE(restarted());
    for (uint32_t i = 0u; i < 2u; ++i) {
        REQUIRE(Checked(cfg.device->WaitIdle()));
        REQUIRE(Checked(app.RenderFrame()));
        REQUIRE(restarted());
        REQUIRE(app.LastExtractedSnapshot().worldKey == newWorld);
        REQUIRE(QueryRuntimePresentationTelemetry(app).spineWorldDraws == 6u);
        REQUIRE(app.Snapshot().uiDrawCommands == app.LastExtractedSnapshot().extractedUiDrawCount);
    }
    REQUIRE(Checked(cfg.device->WaitIdle()));
    std::printf("PASS Spine restart at tick zero: UI=%u, two redraws, six world draws\n", unsigned(enableUi));
    app.Shutdown();
    REQUIRE(!app.HasRetainedMemory());
    std::puts("PASS Spine on_reset initial pose, two pure redraws and first timed update");
    return true;
}

bool CheckCore40And50CombinedSpineUiVfxRebind(AllocatorContext allocator) noexcept {
    Array<uint8_t> npac(allocator), payload(allocator);
    REQUIRE(runtime_spine_fixture::Build(allocator, npac, payload));
    HeapAllocator isolatedHeap;
    const AllocatorContext isoAlloc = isolatedHeap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = rhi::NullDevice::Create(isoAlloc, desc);
    REQUIRE(created.IsOk());
    Unique<rhi::NullDevice> activeDev = std::move(created.Value());

    SpineHost host;
    host.playAtReset = true;
    host.insertWeapon = true;
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = isoAlloc;
    cfg.device = activeDev.Get();
    cfg.scriptHost = &host;
    cfg.gameId = StringView("core40_50_spine");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("zh-Hans");
    cfg.zhHansCsvOverride = StringView("key,text,args,note\nui.hero,英雄预览,,UI\n");
    cfg.enUsCsvOverride = StringView("key,text,args,note\nui.hero,Hero Preview,,UI\n");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;

    PresentationAutoMountRequest request{};
    request.catalogBytes = npac.AsSpan();
    request.payloadBytes = payload.AsSpan();
    request.enableSpine = true;
    request.requireOfficialSpineVendor = true;
    request.autoDiscoverProjectMaterials = false;
    const auto mount = [](void* context, Runtime2DApp& target) noexcept {
        return target.AutoMountPresentationPackage(*static_cast<const PresentationAutoMountRequest*>(context));
    };
    REQUIRE(Checked(app.InitializeWithPackage(cfg, mount, &request)));
    REQUIRE(app.GetLocalizedText(StringView("ui.hero")).Equals(StringView("英雄预览")));
    REQUIRE(Checked(activeDev->WaitIdle()));
    REQUIRE(Checked(app.StepFixedTicks(1u)));
    const auto actorEntity = host.results[0].resultHandle;
    REQUIRE(actorEntity.IsValid() && actorEntity.kind == pc::ObjectKind::Entity);

    const auto rtHero = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    const auto rtShop = CreateRuntimeOffscreenTarget(app, 96u, 96u);
    REQUIRE(rtHero.IsOk() && rtShop.IsOk());
    OffscreenCameraConfig camHero{};
    camHero.position = Vec2(200.0f, 64.0f);
    camHero.renderLivePresentation = true;
    OffscreenCameraConfig camShop{};
    camShop.position = Vec2(420.0f, 220.0f);
    camShop.renderLivePresentation = false;
    REQUIRE(Checked(SetRuntimeOffscreenTargetCamera(app, rtHero.Value(), camHero)));
    REQUIRE(Checked(SetRuntimeOffscreenTargetCamera(app, rtShop.Value(), camShop)));

    // Mount combined offscreen Sample <nova-view> + Direct Spine <nova-view> + isolated second window.
    UiSlotMountDesc heroSlots[2]{};
    heroSlots[0].viewKey = StringView("preview");
    heroSlots[0].targetSlot = rtHero.Value();
    heroSlots[0].worldSpaceSource = true;
    heroSlots[0].interactive = true;
    heroSlots[0].sourceWidth = 128.0f;
    heroSlots[0].sourceHeight = 128.0f;
    heroSlots[1].viewKey = StringView("hero_direct");
    heroSlots[1].spineActor = true;
    heroSlots[1].sourceInstanceId = EntityHandle::Pack(actorEntity.slot - 1u, actorEntity.generation).raw;
    heroSlots[1].worldSpaceSource = true;
    heroSlots[1].interactive = true;
    heroSlots[1].sourceWidth = 128.0f;
    heroSlots[1].sourceHeight = 128.0f;
    UiSlotMountDesc shopSlot{};
    shopSlot.viewKey = StringView("preview");
    shopSlot.targetSlot = rtShop.Value();
    shopSlot.worldSpaceSource = true;
    shopSlot.interactive = true;
    shopSlot.sourceWidth = 96.0f;
    shopSlot.sourceHeight = 96.0f;
    REQUIRE(Checked(MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("char_win"),
                                                                Span<const UiSlotMountDesc>(heroSlots, 2u))));
    REQUIRE(Checked(MountRuntimeUiPresentationDocumentForWindow(app, 2u, StringView("shop_win"),
                                                                Span<const UiSlotMountDesc>(&shopSlot, 1u))));

    constexpr const char* kHeroWin =
        "<rml><head><title>Hero</title></head><body style='width:640px;height:384px;'>"
        "<nova-view id='nv_rt' view-key='preview' input-mode='box' "
        "style='display:block;position:absolute;left:16px;top:16px;width:128px;height:128px;pointer-events:auto;'/>"
        "<nova-view id='nv_dir' view-key='hero_direct' input-mode='box' "
        "style='display:block;position:absolute;left:160px;top:16px;width:128px;height:128px;pointer-events:auto;'/>"
        "</body></rml>";
    constexpr const char* kShopWin =
        "<rml><head><title>Shop</title></head><body style='width:640px;height:384px;'>"
        "<nova-view id='nv_shop' view-key='preview' input-mode='box' "
        "style='display:block;position:absolute;left:320px;top:16px;width:96px;height:96px;pointer-events:auto;'/>"
        "</body></rml>";
    constexpr const char* kModalWin =
        "<rml><head><title>Modal</title></head><body style='width:640px;height:384px;'>"
        "<div style='display:block;position:absolute;left:0px;top:0px;width:640px;height:384px;background-color:#101820;'></div>"
        "</body></rml>";
    REQUIRE(Checked(app.PushUiWindow(StringView("char_win"), StringView(kHeroWin), UiLayerMode::Overlay)));
    REQUIRE(Checked(app.PushUiWindow(StringView("shop_win"), StringView(kShopWin), UiLayerMode::Overlay)));

    // Single Spine pose evaluation shared across world + offscreen RT + Direct <nova-view>.
    REQUIRE(Checked(activeDev->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto f1 = QueryRuntimePresentationTelemetry(app);
    REQUIRE(f1.spineWorldDraws >= 7u && f1.uiSlotDrawsLastFrame >= 2u);
    REQUIRE(Checked(activeDev->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto f2 = QueryRuntimePresentationTelemetry(app);
    REQUIRE(f2.spinePoseEvaluations == f1.spinePoseEvaluations + 1u);

    // 0-dt redraw must NOT re-evaluate Spine pose.
    REQUIRE(Checked(activeDev->WaitIdle()));
    REQUIRE(Checked(app.RenderFrame()));
    REQUIRE(QueryRuntimePresentationTelemetry(app).spinePoseEvaluations == f2.spinePoseEvaluations);

    // Pause split-domain: Spine & world visual freeze while UI unscaled clock ticks.
    app.SetPaused(true);
    for (uint32_t i = 0u; i < 4u; ++i) {
        REQUIRE(Checked(activeDev->WaitIdle()));
        REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    }
    const auto pausedTel = QueryRuntimePresentationTelemetry(app);
    REQUIRE(pausedTel.spinePoseEvaluations == f2.spinePoseEvaluations);
    REQUIRE(pausedTel.worldVisualAdvances == f2.worldVisualAdvances);
    REQUIRE(pausedTel.uiUnscaledAdvances == f2.uiUnscaledAdvances + 4u);
    app.SetPaused(false);

    // Locale switch & invalid locale rollback.
    REQUIRE(app.SetLocale(StringView("xx-BAD")).IsErr());
    REQUIRE(app.GetLocalizedText(StringView("ui.hero")).Equals(StringView("英雄预览")));
    REQUIRE(Checked(app.SetLocale(StringView("en-US"))));
    REQUIRE(app.GetLocalizedText(StringView("ui.hero")).Equals(StringView("Hero Preview")));

    // CORE-48 G-01 modal barrier: Modal window blocks <nova-view> hit & click penetration.
    const auto hitBefore = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    REQUIRE(hitBefore.IsOk() && hitBefore.Value().hit);
    REQUIRE(Checked(app.PushUiWindow(StringView("modal_guard"), StringView(kModalWin), UiLayerMode::Modal)));
    REQUIRE(Checked(activeDev->WaitIdle()));
    REQUIRE(Checked(app.RenderFrame()));
    const auto hitModal = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    const auto clickModal = ClickRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f), 42u);
    REQUIRE(hitModal.IsErr() || !hitModal.Value().hit);
    REQUIRE(clickModal.IsErr() || !clickModal.Value().hit);
    REQUIRE(Checked(app.PopUiWindow()));
    REQUIRE(Checked(activeDev->WaitIdle()));
    REQUIRE(Checked(app.RenderFrame()));
    const auto hitRestored = HitTestRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f));
    REQUIRE(hitRestored.IsOk() && hitRestored.Value().hit);

    // DEFECT-CORE50-01: 12 full OnDeviceLost() + RebindDevice() cycles -> exact 0 B steady-state growth.
    uint64_t bytesC4 = 0u;
    uint64_t bytesC8 = 0u;
    uint64_t bytesC12 = 0u;
    for (uint32_t cyc = 1u; cyc <= 12u; ++cyc) {
        activeDev->CompleteAllSubmissions();
        app.OnDeviceLost();
        activeDev->Poll();
        activeDev->CollectGarbage();
        REQUIRE(activeDev->Stats().liveResources == 0u);
        auto nextDev = rhi::NullDevice::Create(isoAlloc, desc);
        REQUIRE(nextDev.IsOk());
        REQUIRE(Checked(app.RebindDevice(nextDev.Value().Get())));
        activeDev = std::move(nextDev.Value());
        REQUIRE(CheckPageIsolation(app));
        camHero.position.x = 200.0f + static_cast<float>(cyc % 4u);
        REQUIRE(Checked(SetRuntimeOffscreenTargetCamera(app, rtHero.Value(), camHero)));
        activeDev->CompleteAllSubmissions();
        REQUIRE(Checked(app.RenderFrame()));
        activeDev->CompleteAllSubmissions();
        activeDev->Poll();
        activeDev->CollectGarbage();
        const auto hitPost = ClickRuntimeNovaViewLogical(app, Vec2(80.0f, 80.0f), 300u + cyc);
        REQUIRE(hitPost.IsOk() && hitPost.Value().hit);
        if (cyc == 4u) bytesC4 = isolatedHeap.ActiveBytes();
        if (cyc == 8u) bytesC8 = isolatedHeap.ActiveBytes();
        if (cyc == 12u) bytesC12 = isolatedHeap.ActiveBytes();
    }
    REQUIRE(bytesC4 > 0u && bytesC8 == bytesC4 && bytesC12 == bytesC8);
    std::printf("PASS CORE40/50 Spine+UI+Offscreen+Modal+Rebind cycles=12 c4=%llu c8=%llu c12=%llu delta8=%lld\n",
                static_cast<unsigned long long>(bytesC4), static_cast<unsigned long long>(bytesC8),
                static_cast<unsigned long long>(bytesC12),
                static_cast<long long>(bytesC12) - static_cast<long long>(bytesC4));

    app.Shutdown();
    REQUIRE(!app.HasRetainedMemory());
    activeDev->CompleteAllSubmissions();
    activeDev->Poll();
    activeDev->CollectGarbage();
    REQUIRE(activeDev->Stats().liveResources == 0u);
    activeDev.Reset();
    REQUIRE(isolatedHeap.ActiveCount() == 0u && isolatedHeap.ActiveBytes() == 0u &&
            isolatedHeap.InvalidDeallocationCount() == 0u);
    return true;
}

// ============================================================================
// Wave 12: Official Spine 4.2 Bone-Socket World Transforms & Animation Events
//          -> LiveVfxMultiNodeInstance Attachment, Event Bursts & Fail-Safe
// ============================================================================

struct W12SpinePages {
    FixedArray<uint64_t, 8u> ids{};
    uint32_t count = 0u;
    uint32_t generation = 1u;

    static Result<void> Upload(void* context, uint64_t id, uint32_t, uint32_t, asset::Bytes) noexcept {
        auto& p = *static_cast<W12SpinePages*>(context);
        if (p.count >= p.ids.Size()) {
            return Error{ErrorCode::OutOfCapacity, {}, {}, 0u};
        }
        p.ids[p.count++] = id;
        return {};
    }

    static rhi::TextureHandle Resolve(const void* context, uint64_t id) noexcept {
        const auto& p = *static_cast<const W12SpinePages*>(context);
        if (id != 0u) {
            for (uint32_t i = 0u; i < p.count; ++i) {
                if (p.ids[i] == id) {
                    return rhi::MakeHandle<rhi::TextureTag>(1u, i + 1u, p.generation);
                }
            }
        }
        return {};
    }

    static void Release(void* context, uint64_t id) noexcept {
        auto& p = *static_cast<W12SpinePages*>(context);
        for (uint32_t i = 0u; i < p.count; ++i) {
            if (p.ids[i] == id) {
                p.ids[i] = p.ids[--p.count];
                return;
            }
        }
    }
};

bool BuildW12TwoNodeNef1Plan(AllocatorContext allocator, Shared<vfx::Nef1Plan>& outPlan) noexcept {
    Array<uint8_t> body(allocator);
    const auto pushU8 = [&](uint8_t v) noexcept -> bool { return body.TryPushBack(v); };
    const auto pushU16 = [&](uint16_t v) noexcept -> bool {
        return pushU8(static_cast<uint8_t>(v & 0xFFu)) && pushU8(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    };
    const auto pushU32 = [&](uint32_t v) noexcept -> bool {
        return pushU16(static_cast<uint16_t>(v & 0xFFFFu)) && pushU16(static_cast<uint16_t>((v >> 16u) & 0xFFFFu));
    };
    const auto pushI32 = [&](int32_t v) noexcept -> bool { return pushU32(static_cast<uint32_t>(v)); };
    const auto pushU64 = [&](uint64_t v) noexcept -> bool {
        return pushU32(static_cast<uint32_t>(v & 0xFFFFFFFFu)) &&
               pushU32(static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
    };
    const auto pushF32 = [&](float f) noexcept -> bool {
        uint32_t bits = 0u;
        std::memcpy(&bits, &f, sizeof(bits));
        return pushU32(bits);
    };

    // 2 groups (24 B each), 2 nodes (80 B each), 2 bursts (16 B each), 0 death edges, 0 alpha keys,
    // 2 outputs (32 B each), 0 histories, 2 deps (16 B each), 2 variants (40 B each).
    constexpr uint32_t offG = vfx::kNef1HeaderBytes;
    constexpr uint32_t offN = offG + 2u * vfx::kNef1RowBytesG;
    constexpr uint32_t offB = offN + 2u * vfx::kNef1RowBytesN;
    constexpr uint32_t offE = offB + 2u * vfx::kNef1RowBytesB;
    constexpr uint32_t offK = offE;
    constexpr uint32_t offO = offK;
    constexpr uint32_t offH = offO + 2u * vfx::kNef1RowBytesO;
    constexpr uint32_t offD = offH;
    constexpr uint32_t offV = offD + 2u * vfx::kNef1RowBytesD;
    constexpr uint32_t totalBytes = offV + 2u * vfx::kNef1RowBytesV;

    REQUIRE(body.Reserve(totalBytes));
    // Header (144 bytes)
    REQUIRE(pushU8('N') && pushU8('E') && pushU8('F') && pushU8('1'));
    REQUIRE(pushU16(vfx::kNef1BodyVersion));
    REQUIRE(pushU16(vfx::kNef1HeaderBytes));
    REQUIRE(pushU32(totalBytes));
    REQUIRE(pushU16(vfx::kNef1SourceSchema));
    REQUIRE(pushU8(0u)); // qualityTier
    REQUIRE(pushU8(static_cast<uint8_t>(vfx::Nef1ClockKind::Visual)));
    REQUIRE(pushU64(UINT64_C(0x5731325646580001))); // assetGuid
    REQUIRE(pushU64(UINT64_C(0x123456789ABCDEF0))); // defaultSeed
    REQUIRE(pushU32(0u));                           // variant
    REQUIRE(pushU16(60u));                          // stepHz
    REQUIRE(pushU8(static_cast<uint8_t>(vfx::Nef1SimMode::CpuOnly)));
    REQUIRE(pushU8(static_cast<uint8_t>(vfx::Nef1RecoveryPolicy::Continuous)));
    REQUIRE(pushU32(0u));  // featureBits
    REQUIRE(pushU32(64u)); // maxLiveSlots (32 + 32)
    REQUIRE(pushU32(0u));  // maxHistoryPoints
    REQUIRE(pushU32(0u));  // maxParentEventsPerStep
    REQUIRE(pushU32(0u));  // maxCascadeBirthRequestsPerStep
    REQUIRE(pushU32(0u));  // reserved0
    // 9 section ranges (offset, count)
    REQUIRE(pushU32(offG) && pushU32(2u));
    REQUIRE(pushU32(offN) && pushU32(2u));
    REQUIRE(pushU32(offB) && pushU32(2u));
    REQUIRE(pushU32(offE) && pushU32(0u));
    REQUIRE(pushU32(offK) && pushU32(0u));
    REQUIRE(pushU32(offO) && pushU32(2u));
    REQUIRE(pushU32(offH) && pushU32(0u));
    REQUIRE(pushU32(offD) && pushU32(2u));
    REQUIRE(pushU32(offV) && pushU32(2u));
    REQUIRE(pushU64(0u)); // reserved1
    REQUIRE(body.Size() == offG);

    // Section G: 2 independent groups
    for (uint32_t g = 0u; g < 2u; ++g) {
        REQUIRE(pushU32(10u + g * 10u)); // minEmitterId (10, 20)
        REQUIRE(pushU16(static_cast<uint16_t>(1u << g)));
        REQUIRE(pushU8(vfx::Nef1Path_AllKnown));
        REQUIRE(pushU8(vfx::Nef1Path_Cpu));
        REQUIRE(pushU32(32u));
        REQUIRE(pushU32(0u));
        REQUIRE(pushU32(0u));
        REQUIRE(pushU32(0u));
    }
    REQUIRE(body.Size() == offN);

    // Section N: 2 nodes (node 0 = Local emitterId 10, node 1 = World emitterId 20)
    for (uint32_t n = 0u; n < 2u; ++n) {
        REQUIRE(pushU32(10u + n * 10u));
        REQUIRE(pushU16(static_cast<uint16_t>(n)));
        REQUIRE(pushU8(static_cast<uint8_t>(n == 0u ? vfx::Nef1SpaceKind::Local : vfx::Nef1SpaceKind::World)));
        REQUIRE(pushU8(0u));  // featureBits
        REQUIRE(pushU32(32u)); // maxParticles
        REQUIRE(pushU32(vfx::Nef1Need_BirthIdTime | vfx::Nef1Need_MotionInit));
        REQUIRE(pushU64(UINT64_C(1000000000))); // 1.0s lifetime
        REQUIRE(pushF32(8.0f) && pushF32(8.0f));
        REQUIRE(pushF32(0.0f) && pushF32(0.0f));
        REQUIRE(pushF32(0.0f) && pushF32(0.0f));
        REQUIRE(pushU32(n) && pushU32(1u));  // bursts
        REQUIRE(pushU32(0u) && pushU32(0u)); // deathEdges
        REQUIRE(pushU32(0u) && pushU32(0u)); // alphaKeys
        REQUIRE(pushU32(n) && pushU32(1u));  // outputs
    }
    REQUIRE(body.Size() == offB);

    // Section B: 1 initial burst of 1 particle per node at t = 0
    for (uint32_t b = 0u; b < 2u; ++b) {
        REQUIRE(pushU64(0u));
        REQUIRE(pushU32(1u));
        REQUIRE(pushU32(0u));
    }
    REQUIRE(body.Size() == offO);

    // Section O: 1 Quad output per node
    for (uint32_t o = 0u; o < 2u; ++o) {
        REQUIRE(pushU16(static_cast<uint16_t>(o)));
        REQUIRE(pushU8(static_cast<uint8_t>(vfx::Nef1OutputKind::Quad)));
        REQUIRE(pushU8(0u)); // canvas
        REQUIRE(pushI32(static_cast<int32_t>(o)));
        REQUIRE(pushU16(0u)); // materialDepRow -> D[0]
        REQUIRE(pushU16(1u)); // textureDepRow  -> D[1]
        REQUIRE(pushI32(-1)); // historyRow
        REQUIRE(pushU32(o) && pushU32(1u)); // variants
        REQUIRE(pushU16(0u)); // sortRule
        REQUIRE(pushU16(0u)); // paramSource
        REQUIRE(pushU32(vfx::Nef1Path_Cpu));
    }
    REQUIRE(body.Size() == offD);

    // Section D: strictly sorted ascending by (guid, variant)
    REQUIRE(pushU64(UINT64_C(0x1001)) && pushU32(0u) &&
            pushU16(static_cast<uint16_t>(vfx::Nef1CatalogKind::Material)) && pushU16(0u));
    REQUIRE(pushU64(UINT64_C(0x2001)) && pushU32(0u) &&
            pushU16(static_cast<uint16_t>(vfx::Nef1CatalogKind::Texture)) && pushU16(0u));
    REQUIRE(body.Size() == offV);

    // Section V: 1 Cpu variant per output
    for (uint32_t v = 0u; v < 2u; ++v) {
        REQUIRE(pushU16(static_cast<uint16_t>(v)));
        REQUIRE(pushU8(vfx::Nef1Path_Cpu));
        REQUIRE(pushU8(0u));
        REQUIRE(pushU32(1u));
        for (uint32_t k = 0u; k < 32u; ++k) {
            REQUIRE(pushU8(static_cast<uint8_t>(0xA0u + v * 0x10u + k)));
        }
    }
    REQUIRE(body.Size() == totalBytes);

    vfx::Nef1Diagnostic diag{};
    auto parsed = vfx::ValidateAndReadNef1Body(body.AsSpan(), allocator, &diag);
    if (parsed.IsErr()) {
        std::fprintf(stderr, "W12 NEF1 build failed: %s\n", diag.message);
        return false;
    }
    outPlan = MakeShared<vfx::Nef1Plan>(allocator, std::move(parsed.Value()));
    return outPlan.IsValid();
}

bool BuildW12OfficialSpineCatalog(AllocatorContext allocator, Array<uint8_t>& npac, Array<uint8_t>& payload) noexcept {
    static constexpr char kAtlas[] =
        "\npage0.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "body_tex\n"
        "  bounds: 0, 0, 64, 64\n"
        "blade_tex\n"
        "  bounds: 64, 0, 64, 64\n"
        "\npage1.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "armor_tex\n"
        "  bounds: 0, 0, 64, 64\n";

    static constexpr char kJson[] = R"json({
        "skeleton":{"spine":"4.2.43"},
        "bones":[
            {"name":"root"},
            {"name":"hand","parent":"root","x":20,"y":10,"rotation":90},
            {"name":"weapon_socket","parent":"hand","x":10,"y":0,"scaleX":2,"scaleY":0.5}
        ],
        "slots":[
            {"name":"body","bone":"root","attachment":"body_att"},
            {"name":"weapon","bone":"weapon_socket","attachment":"weapon_att"}
        ],
        "skins":[
            {"name":"default","attachments":{
                "body":{"body_att":{"path":"body_tex","width":20,"height":20}},
                "weapon":{"weapon_att":{"path":"blade_tex","width":32,"height":8}}}}
        ],
        "events":{
            "footstep":{"int":1,"float":0.4,"string":"stone_left"},
            "hit_frame":{"int":42,"float":1.25,"string":"slash_heavy"},
            "vfx_trigger":{"int":7,"float":0.75,"string":"spark_burst"}
        },
        "animations":{
            "idle":{
                "bones":{"root":{"translate":[{"time":0,"x":0,"y":0},{"time":1.0,"x":0,"y":0}]}}
            },
            "run":{
                "bones":{"root":{"translate":[{"time":0,"x":30,"y":0},{"time":0.5,"x":30,"y":0}]}},
                "events":[
                    {"time":0.10,"name":"footstep","int":1,"float":0.4,"string":"stone_left"},
                    {"time":0.20,"name":"hit_frame","int":42,"float":1.25,"string":"slash_heavy"},
                    {"time":0.30,"name":"vfx_trigger","int":7,"float":0.75,"string":"spark_burst"}
                ]
            },
            "attack":{
                "bones":{
                    "root":{"translate":[{"time":0,"x":0,"y":0},{"time":0.8,"x":0,"y":0}]},
                    "hand":{"rotate":[{"time":0,"value":0},{"time":0.4,"value":-45}]}
                },
                "events":[
                    {"time":0.15,"name":"hit_frame","int":99,"float":2.5,"string":"crit_strike"}
                ]
            }
        }
    })json";

    spine::Spn1PageEntry pages[2]{};
    for (uint32_t i = 0u; i < 2u; ++i) {
        pages[i].textureGuid = 0x21u + i;
        pages[i].width = pages[i].height = 256u;
        pages[i].srcEncoding = spine::Spn1ColorEncoding::Straight;
        pages[i].uploadEncoding = spine::Spn1ColorEncoding::Premultiplied;
        pages[i].filter = spine::Spn1FilterMode::Linear;
        pages[i].wrapU = pages[i].wrapV = spine::Spn1WrapMode::Clamp;
    }
    spine::Spn1BuildSpec spec{};
    spec.format = spine::Spn1Format::Json;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.scale = 1.0f;
    spec.requiredCapabilities = 0u;
    spec.skeletonBytes = {reinterpret_cast<const uint8_t*>(kJson), sizeof(kJson) - 1u};
    spec.atlasBytes = {reinterpret_cast<const uint8_t*>(kAtlas), sizeof(kAtlas) - 1u};
    spec.pages = {pages, 2u};
    spec.capacity = {3u, 2u, 64u, 192u, 8u, 512u, 1024u, 16u};
    spec.prependNbl1Envelope = true;

    Array<uint8_t> spn1(allocator);
    REQUIRE(spn1.Reserve(4096u));
    for (uint32_t k = 0u; k < 4096u; ++k) REQUIRE(spn1.TryPushBack(0u));
    const auto built = spine::EncodeSpn1Payload(spec, spn1.AsSpan());
    REQUIRE(built.IsOk());

    npac.Clear();
    payload.Clear();
    REQUIRE(npac.Reserve(284u) && payload.Reserve(2u * (8u + 256u * 256u * 4u) + built.Value() + 64u));
    runtime_spine_fixture::Write(npac, 0x4341504eu);
    runtime_spine_fixture::Write(npac, 1u);
    runtime_spine_fixture::Write(npac, 0u);
    runtime_spine_fixture::Write(npac, 3u);
    runtime_spine_fixture::Write(npac, 2u);
    runtime_spine_fixture::Write(npac, 1u);
    runtime_spine_fixture::Write(npac, 0u, 8u);
    for (uint32_t i = 0u; i < 3u; ++i) {
        const size_t start = payload.Size();
        if (i == 2u) {
            for (size_t k = 0u; k < built.Value(); ++k) REQUIRE(payload.TryPushBack(spn1[k]));
        } else {
            runtime_spine_fixture::Write(payload, 0x3147524eu);
            runtime_spine_fixture::Write(payload, 256u, 2u);
            runtime_spine_fixture::Write(payload, 256u, 2u);
            for (uint32_t j = 0u; j < 256u * 256u; ++j) runtime_spine_fixture::Write(payload, 0x802080ffu);
        }
        const size_t size = payload.Size() - start;
        runtime_spine_fixture::Write(npac, 0x21u + i, 8u);
        runtime_spine_fixture::Write(npac, 0u);
        runtime_spine_fixture::Write(npac, i == 2u ? 8u : 1u, 2u);
        runtime_spine_fixture::Write(npac, 1u, 2u);
        runtime_spine_fixture::Write(npac, 1u, 8u);
        runtime_spine_fixture::Write(npac, start, 8u);
        runtime_spine_fixture::Write(npac, size);
        runtime_spine_fixture::Write(npac, 0u);
        runtime_spine_fixture::Write(npac, i == 2u ? 2u : 0u);
        runtime_spine_fixture::Write(npac, 0u);
        const auto sha = asset::ComputeSha256({payload.Data() + start, size});
        for (const uint8_t c : sha.bytes) REQUIRE(npac.TryPushBack(c));
    }
    runtime_spine_fixture::Write(npac, 0u);
    runtime_spine_fixture::Write(npac, 1u);
    runtime_spine_fixture::Write(npac, 2u);
    return true;
}

bool CheckWave12SpineVfxSocketAndEvents(AllocatorContext allocator) noexcept {
    // 1. Mount official Spine 4.2 catalog on RuntimeSpine + PresentationScene.
    Array<uint8_t> npac(allocator), payload(allocator);
    REQUIRE(BuildW12OfficialSpineCatalog(allocator, npac, payload));
    auto catalog = asset::PresentationCatalog::Parse(allocator, npac.AsSpan(), true, payload.Size());
    REQUIRE(catalog.IsOk());

    W12SpinePages pages{};
    const internal::SpinePageStore store{&pages, &W12SpinePages::Upload, &W12SpinePages::Resolve,
                                         &W12SpinePages::Release};
    internal::RuntimeSpine liveSpine(allocator);
    REQUIRE(Checked(liveSpine.Mount(catalog.Value(), payload.AsSpan(), store, 1u, 1u)));

    scene::ComponentRegistry registry(allocator);
    scene::PresentationScene presScene(PackWorld(1u, 1u), 8u, registry, allocator);
    REQUIRE(Checked(presScene.Initialize()));
    const EntityUUID heroUuid{12u, 101u};
    const auto heroRes = presScene.SpawnEntity(heroUuid, Transform2D::Translation(Vec2(100.0f, 50.0f)));
    REQUIRE(heroRes.IsOk());
    const EntityRef hero = heroRes.Value();

    internal::SpineActionRequest playReq{};
    playReq.action = internal::SpineAction::Play;
    playReq.entity = hero;
    playReq.uuid = heroUuid;
    playReq.assetGuid = 0x23u;
    playReq.key = 2u; // idle
    playReq.loop = true;
    REQUIRE(liveSpine.Execute(presScene, playReq).IsOk());
    REQUIRE(Checked(liveSpine.Advance(presScene, 1u, 0.05f)));

    // 2. Initialize NullDevice + Renderer2D + Graphics2D + 2-node LiveVfxMultiNodeInstance.
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(allocator, devDesc);
    REQUIRE(devRes.IsOk());
    rhi::IDevice* device = devRes.Value().Get();

    Renderer2DConfig rcfg{};
    rcfg.allocator = allocator;
    rcfg.device = device;
    rcfg.width = 640u;
    rcfg.height = 384u;
    Renderer2D renderer;
    REQUIRE(Checked(renderer.Initialize(rcfg)));
    render::Graphics2D graphics;
    REQUIRE(Checked(graphics.Initialize(allocator)));

    Shared<vfx::Nef1Plan> plan;
    REQUIRE(BuildW12TwoNodeNef1Plan(allocator, plan));

    LiveVfxNodeBridgeConfig nodeCfgs[2]{};
    nodeCfgs[0].nodeRow = 0u;
    nodeCfgs[0].extraLifetimeSec = 0.6f;
    nodeCfgs[0].extraVelocity = Vec2(0.0f, 0.0f);
    nodeCfgs[0].extraSize = Vec2(10.0f, 10.0f);
    nodeCfgs[0].extraColorRGBA = 0xFFFFFFFFu;
    nodeCfgs[1].nodeRow = 1u;
    nodeCfgs[1].extraLifetimeSec = 0.6f;
    nodeCfgs[1].extraVelocity = Vec2(12.0f, 0.0f);
    nodeCfgs[1].extraSize = Vec2(6.0f, 6.0f);
    nodeCfgs[1].extraColorRGBA = 0xFFFFFFFFu;

    LiveVfxMultiNodeStartDesc fxDesc{};
    fxDesc.plan = plan;
    fxDesc.worldKey = 1u;
    fxDesc.instanceId = 7001u;
    fxDesc.playGeneration = 3u;
    fxDesc.requestedMode = vfx::Nef1SimMode::CpuOnly;
    fxDesc.initialSocket.socketId = 1u;
    fxDesc.initialSocket.position = Vec2(0.0f, 0.0f);
    fxDesc.computeEnabled = false;
    fxDesc.nodeConfigs = Span<const LiveVfxNodeBridgeConfig>(nodeCfgs, 2u);
    fxDesc.dynamicParticleCapacity = 64u;

    LiveVfxBackend unboundBackend{};
    LiveVfxMultiNodeInstance fx;
    REQUIRE(Checked(fx.Start(allocator, fxDesc, unboundBackend, renderer)));
    const uint32_t originalPlayGen = fx.PlayGeneration();
    REQUIRE(originalPlayGen == 3u && fx.NodeCount() == 2u && fx.IsEmitting());

    // 3. Official Spine 4.2 live bone-socket -> LiveVfxMultiNodeInstance world-space attachment.
    //    Switch hero to "attack" at t = 0.40s:
    //    host = Translation(100, 50), hand rotates to +45deg Spine Y-up (-45deg Nova Y-down),
    //    weapon_socket world pos = (127.07107, 32.92893), rot = -pi/4, scale = (2.0, 0.5).
    REQUIRE(liveSpine.PlayAnimationByName(presScene, hero, 0u, StringView("attack"), false, 0.0f).IsOk());
    REQUIRE(Checked(liveSpine.Advance(presScene, 2u, 0.40f)));
    // Drain attack's 0.15s hit_frame so the event queue starts clean for section 4 below.
    FixedArray<spine_2d::SpineAnimationEvent, 8u> discardBuf{};
    REQUIRE(liveSpine.DrainAnimationEvents(presScene, hero, discardBuf.AsSpan()) == 1u);

    SpineVfxSocketAttachment attach{};
    attach.spineInstanceId = hero.local.raw;
    REQUIRE(attach.SetBoneName(StringView("weapon_socket")));
    attach.vfxInstanceId = fx.InstanceId();
    attach.expectedPlayGeneration = originalPlayGen;
    attach.offsetX = 4.0f;
    attach.offsetY = 2.0f;
    attach.followRotation = true;
    attach.followScale = true;
    attach.detachOnInactive = false;

    const auto syncRes = SyncRuntimeSpineVfxSocketAttachment(attach, liveSpine, presScene, hero, fx);
    REQUIRE(Checked(syncRes));
    REQUIRE(syncRes.Value().status == SpineVfxSocketSyncStatus::Updated);
    REQUIRE(syncRes.Value().preservedPlayGeneration == originalPlayGen && fx.PlayGeneration() == originalPlayGen);
    REQUIRE(syncRes.Value().resolvedSocket.teleportReset);

    // Expected world offset: ox = 4 * 2 = 8, oy = 2 * 0.5 = 1, rotated by -pi/4 (cos=+0.7071, sin=-0.7071):
    // dx = 8*cos - 1*sin = 9*0.70710678 = 6.363961, dy = 8*sin + 1*cos = -7*0.70710678 = -4.949747.
    constexpr float kInvSqrt2 = 0.70710678f;
    const float expectedX = 100.0f + 20.0f + 10.0f * kInvSqrt2 + 9.0f * kInvSqrt2;
    const float expectedY = 50.0f - (10.0f + 10.0f * kInvSqrt2) - 7.0f * kInvSqrt2;
    const LiveVfxSocketTransform& sock = fx.SocketTransform();
    REQUIRE(fabsf(sock.position.x - expectedX) < 0.08f && fabsf(sock.position.y - expectedY) < 0.08f);
    REQUIRE(fabsf(sock.rotationRad + 0.78539816f) < 0.01f);
    REQUIRE(fabsf(sock.scale.x - 2.0f) < 0.01f && fabsf(sock.scale.y - 0.5f) < 0.01f);

    // Verify prepared local-space VFX quad tracks the live Spine socket world position.
    REQUIRE(Checked(fx.AdvanceSteps(1u)));
    REQUIRE(Checked(fx.PrepareFrame(unboundBackend, renderer)));
    REQUIRE(fx.PreparedQuadCount() >= 1u);
    bool foundNode0AtSocket = false;
    for (const auto& q : fx.PreparedQuads()) {
        if (q.nodeRow == 0u) {
            REQUIRE(fabsf(q.pos.x - sock.position.x) < 0.1f && fabsf(q.pos.y - sock.position.y) < 0.1f);
            REQUIRE(fabsf(q.rotationRad - sock.rotationRad) < 0.01f);
            foundNode0AtSocket = true;
        }
    }
    REQUIRE(foundNode0AtSocket);

    // Verify followRotation=false / followScale=false disables rotation & scale inheritance cleanly.
    attach.followRotation = false;
    attach.followScale = false;
    const auto syncNoRotScale = SyncRuntimeSpineVfxSocketAttachment(attach, liveSpine, presScene, hero, fx);
    REQUIRE(Checked(syncNoRotScale));
    REQUIRE(syncNoRotScale.Value().status == SpineVfxSocketSyncStatus::Updated);
    REQUIRE(!syncNoRotScale.Value().resolvedSocket.teleportReset);
    REQUIRE(fabsf(fx.SocketTransform().rotationRad) < 1e-5f);
    REQUIRE(fabsf(fx.SocketTransform().scale.x - 1.0f) < 1e-5f && fabsf(fx.SocketTransform().scale.y - 1.0f) < 1e-5f);
    REQUIRE(fabsf(fx.SocketTransform().position.x - (100.0f + 20.0f + 10.0f * kInvSqrt2 + 4.0f)) < 0.08f);
    REQUIRE(fabsf(fx.SocketTransform().position.y - (50.0f - (10.0f + 10.0f * kInvSqrt2) + 2.0f)) < 0.08f);
    REQUIRE(fx.PlayGeneration() == originalPlayGen);

    // Verify fail-closed on NaN/Inf and reflected negative scaleY keeping positive LiveVfxSocketTransform::scale.
    attach.followRotation = true;
    attach.followScale = true;
    spine_2d::SpineBoneSocketTransform badSock{};
    badSock.active = true;
    badSock.x = std::numeric_limits<float>::quiet_NaN();
    const LiveVfxSocketTransform beforeBad = fx.SocketTransform();
    REQUIRE(SyncSpineVfxSocketAttachment(attach, &badSock, fx).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.SocketTransform().position.x == beforeBad.position.x && fx.PlayGeneration() == originalPlayGen);

    spine_2d::SpineBoneSocketTransform reflectedSock{};
    reflectedSock.active = true;
    reflectedSock.x = 50.0f;
    reflectedSock.y = 30.0f;
    reflectedSock.rotationRad = 0.0f;
    reflectedSock.scaleX = 1.5f;
    reflectedSock.scaleY = -2.0f;
    const auto syncReflected = SyncSpineVfxSocketAttachment(attach, &reflectedSock, fx);
    REQUIRE(Checked(syncReflected));
    REQUIRE(fx.SocketTransform().IsFinite() && fabsf(fx.SocketTransform().scale.x - 1.5f) < 1e-5f &&
            fabsf(fx.SocketTransform().scale.y - 2.0f) < 1e-5f);
    REQUIRE(fabsf(fx.SocketTransform().position.x - 56.0f) < 1e-4f &&
            fabsf(fx.SocketTransform().position.y - 26.0f) < 1e-4f);

    // Mismatched vfxInstanceId fails closed without mutating fx.
    SpineVfxSocketAttachment wrongVfx = attach;
    wrongVfx.vfxInstanceId = 99999u;
    REQUIRE(SyncSpineVfxSocketAttachment(wrongVfx, &reflectedSock, fx).Code() == ErrorCode::InvalidHandle);

    // 4. Animation-Event-Triggered VFX Bursts (SpineEventVfxTriggerTable) + Zero-Step Redraw Invariance.
    SpineEventVfxTriggerTable triggerTable{};
    REQUIRE(triggerTable.SetRule(StringView(""), fx.InstanceId(), 2u).Code() == ErrorCode::InvalidArgument);
    REQUIRE(triggerTable.SetRule(StringView("footstep"), 0u, 2u).Code() == ErrorCode::InvalidArgument);
    REQUIRE(triggerTable.SetRule(StringView("footstep"), fx.InstanceId(), 0u).Code() == ErrorCode::InvalidArgument);
    constexpr uint32_t kFootstepTint = 0xFFCCCCCCu;
    constexpr uint32_t kHitTint = 0xFF2244FFu;
    constexpr uint32_t kVfxTriggerTint = 0xFF00EEFFu;
    REQUIRE(Checked(triggerTable.SetRule(StringView("footstep"), fx.InstanceId(), 2u, kFootstepTint, 0u)));
    REQUIRE(Checked(triggerTable.SetRule(StringView("hit_frame"), fx.InstanceId(), 5u, kHitTint, 0u)));
    REQUIRE(Checked(triggerTable.SetRule(StringView("vfx_trigger"), fx.InstanceId(), 4u, kVfxTriggerTint, 1u)));
    REQUIRE(triggerTable.RuleCount() == 3u);

    // Play "run" and advance 0.35s so all 3 deterministic events fire in order: footstep(0.10), hit_frame(0.20), vfx_trigger(0.30).
    REQUIRE(liveSpine.PlayAnimationByName(presScene, hero, 0u, StringView("run"), true, 0.0f).IsOk());
    REQUIRE(Checked(liveSpine.Advance(presScene, 3u, 0.35f)));
    const auto* pendingRunEvents = liveSpine.AnimationEvents(presScene, hero);
    REQUIRE(pendingRunEvents != nullptr && pendingRunEvents->Count() == 3u);

    // Snapshot events before drain so we can also prove dedup invariance on re-submission.
    FixedArray<spine_2d::SpineAnimationEvent, 8u> runEventsCopy{};
    for (uint32_t i = 0u; i < pendingRunEvents->Count(); ++i) {
        runEventsCopy[i] = (*pendingRunEvents)[i];
    }

    LiveVfxMultiNodeInstance* targets[1] = {&fx};
    const Span<LiveVfxMultiNodeInstance*> targetSpan(targets, 1u);

    // 4a. Zero-step redraw BEFORE drain MUST NOT trigger bursts or drain events!
    const auto zeroStepBeforeDrain =
        DrainRuntimeSpineEventsToVfx(triggerTable, hero.local.raw, liveSpine, presScene, hero, 0u, targetSpan);
    REQUIRE(Checked(zeroStepBeforeDrain));
    REQUIRE(zeroStepBeforeDrain.Value().skippedZeroStepRedraw);
    REQUIRE(zeroStepBeforeDrain.Value().eventsDrained == 0u && zeroStepBeforeDrain.Value().burstsTriggered == 0u);
    REQUIRE(fx.PendingExplicitBurstCount() == 0u && liveSpine.AnimationEvents(presScene, hero)->Count() == 3u);

    // 4b. Atomic rollback on invalid emitterIndex: must leave VFX overrides & Spine event queue completely untouched!
    SpineEventVfxTriggerTable badTable{};
    REQUIRE(Checked(badTable.SetRule(StringView("footstep"), fx.InstanceId(), 2u, kFootstepTint, 0u)));
    REQUIRE(Checked(badTable.SetRule(StringView("vfx_trigger"), fx.InstanceId(), 4u, kVfxTriggerTint, 99u)));
    REQUIRE(DrainRuntimeSpineEventsToVfx(badTable, hero.local.raw, liveSpine, presScene, hero, 1u, targetSpan).Code() ==
            ErrorCode::InvalidArgument);
    REQUIRE(fx.PendingExplicitBurstCount() == 0u && !fx.HasStagedOverrides());
    REQUIRE(liveSpine.AnimationEvents(presScene, hero)->Count() == 3u);

    // 4c. Transactional drain & dispatch on simSteps = 1u -> stages + commits all 3 bursts (2 + 5 + 4 = 11 particles).
    const auto dispatched =
        DrainRuntimeSpineEventsToVfx(triggerTable, hero.local.raw, liveSpine, presScene, hero, 1u, targetSpan);
    REQUIRE(Checked(dispatched));
    REQUIRE(!dispatched.Value().skippedZeroStepRedraw);
    REQUIRE(dispatched.Value().eventsDrained == 3u && dispatched.Value().matchedRules == 3u);
    REQUIRE(dispatched.Value().burstsTriggered == 3u && dispatched.Value().totalParticlesRequested == 11u);
    REQUIRE(liveSpine.AnimationEvents(presScene, hero)->IsEmpty());
    REQUIRE(fx.PendingExplicitBurstCount() == 11u && fx.CommittedTintRGBA() == kVfxTriggerTint);
    REQUIRE(fx.PlayGeneration() == originalPlayGen);

    // Advance VFX by 1 step to consume the committed bursts and spawn exact per-node dynamic particles (7 on node 0, 4 on node 1).
    REQUIRE(Checked(fx.AdvanceSteps(1u)));
    REQUIRE(fx.PendingExplicitBurstCount() == 0u && fx.DynamicAliveCount() == 11u);
    REQUIRE(Checked(fx.PrepareFrame(unboundBackend, renderer)));

    uint32_t node0Dyn = 0u, node1Dyn = 0u;
    for (const auto& q : fx.PreparedQuads()) {
        REQUIRE(q.colorRGBA == kVfxTriggerTint);
        if (q.nodeRow == 0u) ++node0Dyn;
        if (q.nodeRow == 1u) ++node1Dyn;
    }
    // Each node also has 1 authored initial particle still alive -> node0 has 1+7=8, node1 has 1+4=5.
    REQUIRE(node0Dyn == 8u && node1Dyn == 5u);

    // 4d. Strict zero-step redraw invariance:
    //     - Zero-dt Spine advance + redraw drain + VFX AdvanceSteps(0) + repeated PrepareFrame/DrawPreparedForCamera
    //     - Re-submitting the exact same drained SpineAnimationEvent batch must skip all 3 as duplicates (0 duplicate bursts!).
    const uint64_t fpBeforeRedraw = fx.PreparedContentFingerprint();
    const uint64_t evalsBeforeRedraw = liveSpine.PoseEvaluations();
    const uint32_t aliveBeforeRedraw = fx.DynamicAliveCount();
    const uint64_t acceptedBeforeRedraw = fx.QueryTelemetry().acceptedSpawns;

    REQUIRE(Checked(liveSpine.Advance(presScene, 4u, 0.0f)));
    REQUIRE(liveSpine.PoseEvaluations() == evalsBeforeRedraw);
    const auto redrawDrain =
        DrainRuntimeSpineEventsToVfx(triggerTable, hero.local.raw, liveSpine, presScene, hero, 0u, targetSpan);
    REQUIRE(Checked(redrawDrain) && redrawDrain.Value().skippedZeroStepRedraw &&
            redrawDrain.Value().burstsTriggered == 0u);

    const auto replayDup = DispatchSpineAnimationEventsToVfx(
        triggerTable, hero.local.raw, Span<const spine_2d::SpineAnimationEvent>(runEventsCopy.Data(), 3u), 1u,
        targetSpan);
    REQUIRE(Checked(replayDup));
    REQUIRE(replayDup.Value().duplicateEventsSkipped == 3u && replayDup.Value().burstsTriggered == 0u);
    REQUIRE(fx.PendingExplicitBurstCount() == 0u);

    REQUIRE(Checked(fx.AdvanceSteps(0u)));
    REQUIRE(Checked(fx.PrepareFrame(unboundBackend, renderer)));
    LiveVfxCameraView cam{};
    cam.viewportId = 1u;
    uint64_t drawOrder = 1u;
    LiveVfxCameraDrawStats drawStats1{}, drawStats2{};
    graphics.BeginFrame();
    REQUIRE(Checked(fx.DrawPreparedForCamera(graphics, renderer, cam, drawOrder, &drawStats1)));
    REQUIRE(Checked(fx.DrawPreparedForCamera(graphics, renderer, cam, drawOrder, &drawStats2)));
    REQUIRE(drawStats1.reusedPreparedFrame && drawStats2.reusedPreparedFrame);
    REQUIRE(drawStats1.quadsDrawn == 13u && drawStats2.quadsDrawn == 13u);
    REQUIRE(fx.PreparedContentFingerprint() == fpBeforeRedraw);
    REQUIRE(fx.DynamicAliveCount() == aliveBeforeRedraw);
    REQUIRE(fx.QueryTelemetry().acceptedSpawns == acceptedBeforeRedraw);

    // 4e. Direct SpineAnimationEventQueue drain helper (DrainAndDispatchSpineEventsToVfx):
    //     zero-step redraw skips drain/bursts, simSteps=1 drains cleanly and triggers burst once.
    {
        spine_2d::SpineAnimationEventQueue directQueue{};
        spine_2d::SpineAnimationEvent directEv{};
        directEv.name.Assign(StringView("hit_frame"));
        directEv.advanceSeq = 99u;
        directEv.playbackId = 77u;
        directEv.trackIndex = 0u;
        directEv.loopIndex = 0u;
        directEv.sourceOrder = 1u;
        REQUIRE(Checked(directQueue.Push(directEv)));

        const auto directZero =
            DrainAndDispatchSpineEventsToVfx(triggerTable, hero.local.raw, directQueue, 0u, targetSpan);
        REQUIRE(Checked(directZero) && directZero.Value().skippedZeroStepRedraw);
        REQUIRE(directZero.Value().eventsDrained == 0u && directZero.Value().burstsTriggered == 0u);
        REQUIRE(directQueue.Count() == 1u && fx.PendingExplicitBurstCount() == 0u);

        const auto directOne =
            DrainAndDispatchSpineEventsToVfx(triggerTable, hero.local.raw, directQueue, 1u, targetSpan);
        REQUIRE(Checked(directOne) && !directOne.Value().skippedZeroStepRedraw);
        REQUIRE(directOne.Value().eventsDrained == 1u && directOne.Value().burstsTriggered == 1u);
        REQUIRE(directOne.Value().totalParticlesRequested == 5u && directQueue.IsEmpty());
        REQUIRE(fx.PendingExplicitBurstCount() == 5u && fx.CommittedTintRGBA() == kHitTint);

        // Second drain on empty queue triggers 0 bursts.
        const auto directEmpty =
            DrainAndDispatchSpineEventsToVfx(triggerTable, hero.local.raw, directQueue, 1u, targetSpan);
        REQUIRE(Checked(directEmpty) && directEmpty.Value().eventsDrained == 0u &&
                directEmpty.Value().burstsTriggered == 0u);
        REQUIRE(Checked(fx.AdvanceSteps(1u)));
        REQUIRE(fx.PendingExplicitBurstCount() == 0u && fx.PlayGeneration() == originalPlayGen);
    }

    // 5. Inactive-bone & destroyed-actor fail-safe (detachOnInactive = false vs true).
    spine_2d::SpineBoneSocketTransform inactiveBone{};
    inactiveBone.active = false;
    attach.detachOnInactive = false;
    const LiveVfxSocketTransform socketBeforeInactive = fx.SocketTransform();
    const auto heldRes = SyncSpineVfxSocketAttachment(attach, &inactiveBone, fx);
    REQUIRE(Checked(heldRes));
    REQUIRE(heldRes.Value().status == SpineVfxSocketSyncStatus::HeldInactive);
    REQUIRE(!heldRes.Value().emissionStopped && attach.attached && fx.IsEmitting());
    REQUIRE(fx.PlayGeneration() == originalPlayGen);
    REQUIRE(fx.SocketTransform().position.x == socketBeforeInactive.position.x &&
            fx.SocketTransform().position.y == socketBeforeInactive.position.y);

    // Now enable detachOnInactive = true and destroy the Spine entity in PresentationScene.
    attach.detachOnInactive = true;
    const auto destroyCmd = scene::SceneCommand::MakeDestroy(allocator, hero);
    REQUIRE(Checked(presScene.CommitBatch({&destroyCmd, 1u}, nullptr)));
    REQUIRE(!liveSpine.HasLiveActor(presScene, hero));

    const auto detachedRes = SyncRuntimeSpineVfxSocketAttachment(attach, liveSpine, presScene, hero, fx);
    REQUIRE(Checked(detachedRes));
    REQUIRE(detachedRes.Value().status == SpineVfxSocketSyncStatus::DetachedInactive);
    REQUIRE(detachedRes.Value().emissionStopped && !attach.attached && !fx.IsEmitting());
    REQUIRE(detachedRes.Value().preservedPlayGeneration == originalPlayGen && fx.PlayGeneration() == originalPlayGen);

    // Subsequent sync on already-detached attachment is a clean no-op.
    const auto skippedRes = SyncRuntimeSpineVfxSocketAttachment(attach, liveSpine, presScene, hero, fx);
    REQUIRE(Checked(skippedRes) && skippedRes.Value().status == SpineVfxSocketSyncStatus::SkippedUnattached);
    REQUIRE(fx.PlayGeneration() == originalPlayGen);

    // Existing VFX particles still step & prepare cleanly after detach without leaking handles.
    REQUIRE(Checked(fx.AdvanceSteps(1u)));
    REQUIRE(Checked(fx.PrepareFrame(unboundBackend, renderer)));

    // Retiring VFX instance cleans up trigger table & skips inactive target cleanly.
    fx.Shutdown();
    REQUIRE(!fx.IsInitialized());
    triggerTable.ResetDispatchHistory();
    const auto retiredDispatch = DispatchSpineAnimationEventsToVfx(
        triggerTable, hero.local.raw, Span<const spine_2d::SpineAnimationEvent>(runEventsCopy.Data(), 3u), 1u,
        targetSpan);
    REQUIRE(Checked(retiredDispatch));
    REQUIRE(retiredDispatch.Value().inactiveTargetsSkipped == 3u && retiredDispatch.Value().burstsTriggered == 0u);
    REQUIRE(triggerTable.RemoveRulesForVfx(fxDesc.instanceId) == 3u && triggerTable.RuleCount() == 0u);

    // 6. Restart & Shutdown zero-leak cleanup on live Runtime2DApp with mounted official Spine catalog.
    SpineHost host{};
    host.playAtReset = true;
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = allocator;
    cfg.device = device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("w12_spine_vfx");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;

    Array<uint8_t> appNpac(allocator), appPayload(allocator);
    REQUIRE(runtime_spine_fixture::Build(allocator, appNpac, appPayload));
    PresentationAutoMountRequest mountReq{};
    mountReq.catalogBytes = appNpac.AsSpan();
    mountReq.payloadBytes = appPayload.AsSpan();
    mountReq.enableSpine = true;
    mountReq.requireOfficialSpineVendor = true;
    mountReq.autoDiscoverProjectMaterials = false;
    const auto mountFn = [](void* context, Runtime2DApp& target) noexcept {
        return target.AutoMountPresentationPackage(*static_cast<const PresentationAutoMountRequest*>(context));
    };
    REQUIRE(Checked(app.InitializeWithPackage(cfg, mountFn, &mountReq)));
    REQUIRE(Checked(device->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    REQUIRE(QueryRuntimePresentationTelemetry(app).spineWorldDraws == 6u);
    REQUIRE(Checked(device->WaitIdle()));
    REQUIRE(Checked(app.Restart()));
    REQUIRE(Checked(device->WaitIdle()));
    REQUIRE(Checked(app.RenderFrame()));
    REQUIRE(QueryRuntimePresentationTelemetry(app).spineWorldDraws == 6u);

    app.Shutdown();
    REQUIRE(!app.HasRetainedMemory());
    attach.Reset();
    triggerTable.Clear();
    liveSpine.ClearActors();
    graphics.ResetState();
    renderer.Shutdown();
    std::puts("PASS Wave 12 official Spine 4.2 bone-socket -> LiveVfxMultiNodeInstance, event bursts, zero-step redraw invariance, inactive fail-safe, Restart/Shutdown cleanup");
    return true;
}
#endif
#endif

#if defined(NOVA_SPINE_D3D12)
bool Run(AllocatorContext allocator, spine_pixel_probe::Probe& gpu) noexcept {
    auto* device = gpu.active;
    Array<uint8_t> manifest(allocator), shaders(allocator);
#else
bool Run(AllocatorContext allocator) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = rhi::NullDevice::Create(allocator, desc);
    REQUIRE(created.IsOk());
    auto* device = created.Value().Get();
#if defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
    auto replacement = rhi::NullDevice::Create(allocator, desc);
    REQUIRE(replacement.IsOk());
#endif
#endif
    SpineHost host;
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = allocator;
    cfg.device = device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("runtime_spine");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
#if defined(NOVA_SPINE_SCRIPT)
    Array<uint8_t> script(allocator);
    REQUIRE(LoadFile("hero.das", script));
    REQUIRE(Checked(host.das.Initialize(allocator)));
    cfg.dasScriptSource = StringView(reinterpret_cast<const char*>(script.Data()), script.Size());
#endif
#if defined(NOVA_SPINE_D3D12)
    REQUIRE(gpu.Load(gpu.shaders, "pso_prewarm.json", manifest));
    REQUIRE(gpu.Load(gpu.shaders, "shaders.nvsh", shaders));
    cfg.buildId = StringView(gpu.buildId);
    cfg.sessionId = 1u;
    cfg.shaderManifestV2 = manifest.AsSpan();
    cfg.builtinNvsh = shaders.AsSpan();
#endif
    REQUIRE(Checked(app.Initialize(cfg)));

    Array<uint8_t> npac(allocator), payload(allocator);
#if defined(NOVA_SPINE_SCRIPT)
    REQUIRE(LoadFile("catalog.npac", npac) && LoadFile("payloads.nbl", payload));
    REQUIRE(host.das.IsWorldContextProgram());
    std::printf("daScript bytes=%zu NPAC bytes=%zu payload bytes=%zu\n", script.Size(), npac.Size(), payload.Size());
#else
    REQUIRE(runtime_spine_fixture::Build(allocator, npac, payload));
#endif
    PresentationMountOptions options{};
    REQUIRE(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options).IsErr());
    options.requireOfficialSpineVendor = true;
    REQUIRE(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options).Code() ==
            ErrorCode::UnsupportedPlatform);
    options.enableSpine = true;
    Validator validator{};
    PresentationAutoMountRequest request{};
    request.requireOfficialSpineVendor = true;
    request.validation.spineContext = &validator;
    request.validation.validateSpine = &Validator::Check;
    request.catalogBytes = npac.AsSpan();
    request.payloadBytes = payload.AsSpan();
    REQUIRE(app.AutoMountPresentationPackage(request).Code() == ErrorCode::UnsupportedPlatform);
    request.enableSpine = true;
#if defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
    REQUIRE(MountRuntimePresentationCatalog(app, {}, {}, options).Code() == ErrorCode::MissingDependency);
    REQUIRE(Checked(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options)));
    const auto priorEpoch = QueryRuntimePresentationTelemetry(app).catalogMountEpoch;
    request.mountCatalog = false;
    REQUIRE(app.AutoMountPresentationPackage(request).Code() == ErrorCode::MissingDependency);
    REQUIRE(validator.calls == 0u);
    request.mountCatalog = true;
    REQUIRE(app.AutoMountPresentationPackage(request).IsErr());
    REQUIRE(validator.calls > 0u && QueryRuntimePresentationTelemetry(app).catalogMountEpoch == priorEpoch);
    validator.allow = true;
    validator.calls = 0u;
    REQUIRE(Checked(app.AutoMountPresentationPackage(request)));
    REQUIRE(validator.calls > 0u);
    const auto initial = QueryRuntimePresentationTelemetry(app);
    REQUIRE(initial.catalogMountEpoch == priorEpoch + 1u);
    REQUIRE(initial.spineEnabled && initial.catalogMounted && initial.catalogRecordCount == 3u);
    REQUIRE(CheckPageIsolation(app));
#if defined(NOVA_SPINE_D3D12)
    REQUIRE(Checked(app.RenderFrame()));
    REQUIRE(gpu.Capture(app, "empty.rgba", false, false));
#endif
    for (uint32_t i = 0; i < 2u; ++i) {
        (void)device->WaitIdle();
        REQUIRE(Checked(app.StepFixedTicks(1u)));
    }
    REQUIRE(host.step == 2u);
    const auto fixedOnly = QueryRuntimePresentationTelemetry(app);
    REQUIRE(fixedOnly.spinePoseEvaluations == 0u && fixedOnly.spineWorldDraws == 0u);
    for (uint32_t i = 0; i < 6u; ++i) {
        const auto& receipt = host.results[i];
        std::printf("receipt %u status=%u code=%u\n", i + 1u, static_cast<unsigned>(receipt.status),
                    static_cast<unsigned>(receipt.errorCode));
        REQUIRE(receipt.IsConsistent());
        if (i == 1u) {
            REQUIRE(receipt.status == pc::ReceiptStatus::Failed && receipt.errorCode != pc::ContractError::Ok);
            REQUIRE(!receipt.resultHandle.IsValid());
        } else {
            REQUIRE(receipt.status == pc::ReceiptStatus::Published && receipt.errorCode == pc::ContractError::Ok);
            REQUIRE(receipt.resultHandle.IsValid());
        }
    }
    const auto& entity = host.results[0].resultHandle;
    REQUIRE(entity.kind == pc::ObjectKind::Entity && entity.slot > 0u);
    REQUIRE(host.results[2].resultHandle.kind == pc::ObjectKind::SpineInstance);
    REQUIRE(host.results[4].resultHandle.kind == pc::ObjectKind::SocketBinding);
    (void)device->WaitIdle();
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto world = QueryRuntimePresentationTelemetry(app);
    REQUIRE(world.spineWorldDraws > 0u && world.spinePoseEvaluations > 0u);
    REQUIRE(world.activeReceipts == 0u);
#if defined(NOVA_SPINE_D3D12)
    REQUIRE(gpu.Capture(app, "world.rgba", true, false));
#endif

    UiSlotMountDesc slot{};
    slot.viewKey = StringView("hero");
    slot.spineActor = true;
    slot.sourceInstanceId = EntityHandle::Pack(entity.slot - 1u, entity.generation + 1u).raw;
    REQUIRE(MountRuntimeUiPresentationDocument(app, 1u, {&slot, 1u}).IsErr());
    slot.sourceInstanceId = EntityHandle::Pack(entity.slot - 1u, entity.generation).raw;
    REQUIRE(MountRuntimeUiPresentationDocument(app, 1u, {&slot, 1u}).IsOk());
    constexpr const char* rml =
        "<rml><head><title>Hero</title></head><body style='width:640px;height:384px;'>"
        "<nova-view id='hero' view-key='hero' input-mode='box' "
        "style='display:block;position:absolute;left:16px;top:16px;width:128px;height:128px;pointer-events:auto;'/>"
        "</body></rml>";
    REQUIRE(Checked(app.PushUiWindow(StringView("preview"), StringView(rml), UiLayerMode::Overlay)));
    for (uint32_t i = 0; i < 3u; ++i) {
        (void)device->WaitIdle();
        REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    }
    auto preview = QueryRuntimePresentationTelemetry(app);
    REQUIRE(preview.spinePoseEvaluations == world.spinePoseEvaluations + 3u);
    REQUIRE(preview.spineWorldDraws > 0u && preview.uiNovaViewRenderCallbacks > 0u &&
            preview.uiSlotDrawsLastFrame > 0u);
    (void)device->WaitIdle();
    REQUIRE(Checked(app.RenderFrame()));
    REQUIRE(QueryRuntimePresentationTelemetry(app).spinePoseEvaluations == preview.spinePoseEvaluations);
    payload[0] ^= 1u;
    REQUIRE(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options).IsErr());
    (void)device->WaitIdle();
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    preview = QueryRuntimePresentationTelemetry(app);
    REQUIRE(preview.catalogMountEpoch == initial.catalogMountEpoch);
    REQUIRE(preview.spineWorldDraws > 0u && preview.uiSlotDrawsLastFrame > 0u);
#if defined(NOVA_SPINE_D3D12)
    REQUIRE(gpu.Capture(app, "direct.rgba", true, true));
#endif
    REQUIRE(Checked(CloseRuntimeUiPresentationDocument(app, 1u, 5u)));
    NotifyRuntimePresentationGpuFenceCompleted(app, 5u);
    REQUIRE(QueryRuntimePresentationTelemetry(app).uiActiveLeases == 0u);
#if defined(NOVA_SPINE_D3D12)
    REQUIRE(Checked(app.PopUiWindow()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    REQUIRE(gpu.Capture(app, "closed.rgba", true, false));
    REQUIRE(Checked(MountRuntimeUiPresentationDocument(app, 2u, {&slot, 1u})));
    REQUIRE(Checked(app.PushUiWindow(StringView("preview"), StringView(rml), UiLayerMode::Overlay)));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    REQUIRE(gpu.Capture(app, "reopened.rgba", true, true));
    const uint64_t beforeLoss = QueryRuntimePresentationTelemetry(app).spinePoseEvaluations;
    const uint32_t generation = app.ActiveDeviceGeneration();
    app.OnDeviceLost();
    REQUIRE(app.IsDeviceLost() && app.RenderFrame().IsErr());
    gpu.old->Reset();
    REQUIRE(Checked(gpu.replacement->Open(*gpu.surface, *gpu.diagnostics, true)));
    REQUIRE(Checked(app.RebindDevice(gpu.replacement)));
    gpu.active = device = gpu.replacement;
    REQUIRE(!app.IsDeviceLost() && app.ActiveDeviceGeneration() != generation);
    REQUIRE(CheckPageIsolation(app));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto recovered = QueryRuntimePresentationTelemetry(app);
    std::printf("rebound poses=%llu -> %llu, world=%u, slot=%u\n", static_cast<unsigned long long>(beforeLoss),
                static_cast<unsigned long long>(recovered.spinePoseEvaluations), recovered.spineWorldDraws,
                recovered.uiSlotDrawsLastFrame);
    REQUIRE(recovered.spinePoseEvaluations == beforeLoss);
    REQUIRE(gpu.Capture(app, "recovered.rgba", true, true));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    REQUIRE(QueryRuntimePresentationTelemetry(app).spinePoseEvaluations == beforeLoss + 1u);
    REQUIRE(gpu.Capture(app, "resumed.rgba", true, true));
#if defined(NOVA_SPINE_SCRIPT)
    // At 0.2 seconds the baked two-page Sequence changes only the 20x20 body region.
    for (uint32_t i = 0u; i < 8u; ++i) {
        REQUIRE(Checked(device->WaitIdle()));
        REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    }
    REQUIRE(QueryRuntimePresentationTelemetry(app).spinePoseEvaluations == beforeLoss + 9u);
    REQUIRE(gpu.Capture(app, "page1.rgba", true, true, true));
#endif
    REQUIRE(Checked(CloseRuntimeUiPresentationDocument(app, 2u, 10u)));
    NotifyRuntimePresentationGpuFenceCompleted(app, 10u);
    REQUIRE(QueryRuntimePresentationTelemetry(app).uiActiveLeases == 0u);
#else
    REQUIRE(Checked(device->WaitIdle()));
    app.OnDeviceLost();
    REQUIRE(app.IsDeviceLost());
    device = replacement.Value().Get();
    REQUIRE(Checked(app.RebindDevice(device)));
    REQUIRE(!app.IsDeviceLost());
    REQUIRE(CheckPageIsolation(app));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    REQUIRE(QueryRuntimePresentationTelemetry(app).spineWorldDraws > 0u);
#endif
#if !defined(NOVA_SPINE_D3D12) && !defined(NOVA_SPINE_SCRIPT)
    REQUIRE(Checked(app.PopUiWindow()));
    constexpr const char* declared =
        "<rml><head><title>Script</title></head><body style='width:640px;height:384px;'>"
        "<nova-view view-key='avatar' data-nova-window='4294967797' data-nova-slot='8589935192' input-mode='none' "
        "style='display:block;width:128px;height:128px;pointer-events:none;'/></body></rml>";
    const auto drawStep = [&]() {
        (void)device->WaitIdle();
        return Checked(app.StepFixedTicks(1u));
    };
    const auto issue = [&](bool bind, pc::ContractError expected) {
        host.previewBind = bind;
        host.previewUnbind = !bind;
        if (!drawStep() || !drawStep() || host.previewPending) return false;
        if (bind && (host.results[0].status != pc::ReceiptStatus::Published ||
                     host.results[1].status != pc::ReceiptStatus::Published)) return false;
        const auto& receipt = host.results[bind ? 2u : 0u];
        const auto status = expected == pc::ContractError::Ok ? pc::ReceiptStatus::Published : pc::ReceiptStatus::Failed;
        if (receipt.errorCode != expected || receipt.status != status) {
            std::printf("Declared slot expected %u got %u\n", unsigned(expected), unsigned(receipt.errorCode));
            return false;
        }
        return receipt.IsConsistent();
    };
    REQUIRE(issue(false, pc::ContractError::NotFound));
    REQUIRE(Checked(app.PushUiWindow("left", declared, UiLayerMode::Overlay)));
    REQUIRE(Checked(app.PushUiWindow("right", declared, UiLayerMode::Overlay)));
    REQUIRE(issue(true, pc::ContractError::DuplicateKey));
    REQUIRE(QueryRuntimePresentationTelemetry(app).uiMountedDocuments == 0u);
    REQUIRE(Checked(app.PopUiWindow()));
    const auto beforePreview = QueryRuntimePresentationTelemetry(app);
    REQUIRE(issue(true, pc::ContractError::Ok));
    // Fixed ticks publish the command receipt. Only visual Update can publish
    // the new actor's first pose. Do not borrow another actor's last snapshot.
    const auto awaitingPose = QueryRuntimePresentationTelemetry(app);
    REQUIRE(awaitingPose.uiMountedDocuments == 1u && awaitingPose.uiSlotDrawsLastFrame == 0u);
    REQUIRE(awaitingPose.spinePoseEvaluations == beforePreview.spinePoseEvaluations);
    REQUIRE(Checked(device->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    const auto afterBind = QueryRuntimePresentationTelemetry(app);
    std::printf("Declared slot docs=%u draws=%u callbacks=%u->%u actors=%u\n",
                afterBind.uiMountedDocuments, afterBind.uiSlotDrawsLastFrame, beforePreview.uiNovaViewRenderCallbacks,
                afterBind.uiNovaViewRenderCallbacks, afterBind.spineWorldDraws);
    REQUIRE(afterBind.uiMountedDocuments == 1u && afterBind.uiSlotDrawsLastFrame == 1u);
    REQUIRE(afterBind.uiNovaViewRenderCallbacks > beforePreview.uiNovaViewRenderCallbacks);
    REQUIRE(afterBind.spineWorldDraws > 0u);
    host.previewSlot = 600u;
    REQUIRE(issue(false, pc::ContractError::NotFound));
    REQUIRE(QueryRuntimePresentationTelemetry(app).uiSlotDrawsLastFrame == 1u);
    host.previewSlot = UINT64_C(0x200000258);
    REQUIRE(issue(true, pc::ContractError::Ok));
    REQUIRE(QueryRuntimePresentationTelemetry(app).uiMountedDocuments == 1u);
    REQUIRE(Checked(app.PopUiWindow()));
    REQUIRE(Checked(app.PushUiWindow("left", declared, UiLayerMode::Overlay)));
    REQUIRE(drawStep());
    const auto reopened = QueryRuntimePresentationTelemetry(app);
    REQUIRE(reopened.uiMountedDocuments == 0u && reopened.uiActiveLeases == 0u && reopened.uiSlotDrawsLastFrame == 0u);
    REQUIRE(issue(false, pc::ContractError::NotFound));
    REQUIRE(issue(true, pc::ContractError::Ok));
    REQUIRE(Checked(device->WaitIdle()));
    REQUIRE(Checked(app.AdvanceFrame(1.0 / 60.0)));
    REQUIRE(QueryRuntimePresentationTelemetry(app).uiSlotDrawsLastFrame == 1u);
    REQUIRE(issue(false, pc::ContractError::Ok));
    const auto unbound = QueryRuntimePresentationTelemetry(app);
    REQUIRE(unbound.uiActiveLeases == 0u && unbound.uiMountedDocuments == 0u && unbound.spineWorldDraws > 0u);
    REQUIRE(Checked(app.PopUiWindow()));
    std::puts("PASS declared Spine slots, duplicate rejection, retry, cross-window isolation, reopen and release");
#endif
    std::printf("Spine app world=%u poses=%llu slotDraws=%u callbacks=%u\n", preview.spineWorldDraws,
                static_cast<unsigned long long>(preview.spinePoseEvaluations), preview.uiSlotDrawsLastFrame,
                preview.uiNovaViewRenderCallbacks);
#else
    // The legacy validation-only path may check the catalog but cannot claim a live provider.
    validator.allow = true;
    REQUIRE(app.AutoMountPresentationPackage(request).Code() == ErrorCode::UnsupportedPlatform);
    REQUIRE(validator.calls == 0u);
    REQUIRE(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options).Code() ==
            ErrorCode::UnsupportedPlatform);
    options.requireOfficialSpineVendor = false;
    REQUIRE(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options).Code() ==
            ErrorCode::UnsupportedPlatform);
    request.requireOfficialSpineVendor = false;
    REQUIRE(Checked(app.AutoMountPresentationPackage(request)));
    REQUIRE(validator.calls > 0u);
    const auto mounted = QueryRuntimePresentationTelemetry(app);
    REQUIRE(mounted.catalogMounted && mounted.catalogRecordCount == 3u);
    options.requireOfficialSpineVendor = true;
    REQUIRE(MountRuntimePresentationCatalog(app, npac.AsSpan(), payload.AsSpan(), options).Code() ==
            ErrorCode::UnsupportedPlatform);
    REQUIRE(QueryRuntimePresentationTelemetry(app).catalogMountEpoch == mounted.catalogMountEpoch);
    for (uint32_t i = 0; i < 2u; ++i) {
        (void)device->WaitIdle();
        REQUIRE(Checked(app.StepFixedTicks(1u)));
    }
    REQUIRE(host.step == 2u && host.results[0].status == pc::ReceiptStatus::Published);
    for (uint32_t i = 1u; i < 6u; ++i) {
        const auto& receipt = host.results[i];
        REQUIRE(receipt.IsConsistent() && receipt.status == pc::ReceiptStatus::Failed);
        REQUIRE(receipt.errorCode == pc::ContractError::UnsupportedPlatform && !receipt.resultHandle.IsValid());
    }
    std::puts("Validation-only catalog accepted, all five Spine operations rejected");
#endif
    app.Shutdown();
    REQUIRE(!app.HasRetainedMemory());
    return true;
}
} // namespace

#if defined(NOVA_SPINE_D3D12)
int main(int argc, char** argv) {
    nova::HeapAllocator heap;
#if defined(NOVA_SPINE_SCRIPT)
    if (argc != 4) return 2;
    package = argv[3];
#else
    if (argc != 3) return 2;
#endif
    if (!nova::spine_pixel_probe::Hardware(heap.Context(), argv[1], argv[2], &Run) ||
        heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount())
        return 1;
    std::puts("PASS P23 Spine Runtime2DApp (D3D12)");
    return 0;
}
#else
#if defined(NOVA_SPINE_SCRIPT)
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    package = argv[1];
#elif defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
int main(int argc, char** argv) {
    if (argc != 1 && argc != 3) return 2;
#else
int main() {
#endif
    nova::HeapAllocator heap;
#if !defined(NOVA_SPINE_SCRIPT) && defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
    if (!CheckSpineInsertion(heap.Context(), nullptr, nullptr)) return 1;
    if (argc == 3 && !CheckSpineInsertion(heap.Context(), argv[1], argv[2])) return 1;
    if (!CheckInitialSpinePose(heap.Context(), false) || !CheckInitialSpinePose(heap.Context(), true)) return 1;
    if (!CheckCore40And50CombinedSpineUiVfxRebind(heap.Context())) return 1;
    if (!CheckWave12SpineVfxSocketAndEvents(heap.Context())) return 1;
#endif
    if (!Run(heap.Context()) || heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount())
        return 1;
    std::puts("PASS P23 Spine Runtime2DApp (NullDevice)");
    return 0;
}
#endif
