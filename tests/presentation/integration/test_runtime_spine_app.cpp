// P23: formal catalog -> script receipts -> world and RmlUi mesh consumers.
// The NullDevice validates the host and RHI command path, not final hardware pixels.
#include <cstdio>

#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "runtime_spine_fixture.hpp"
#include "script_world_api.hpp"
#include "world/entity.hpp"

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
#endif
    if (!Run(heap.Context()) || heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount())
        return 1;
    std::puts("PASS P23 Spine Runtime2DApp (NullDevice)");
    return 0;
}
#endif
