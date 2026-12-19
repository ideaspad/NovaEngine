// P23 Closeout Stream 1: End-to-End Live Runtime2DApp Presentation Integration Test.
//
// Exercises REAL Runtime2DApp + REAL NullDevice + REAL RmlUi 6.1 (<nova-view>) +
// REAL IScriptHost2D (P21 Group-6 presentation ops) + REAL NPAC catalog mount (empty,
// populated with P00/P09/P12 4-node NEF1 ab00000000000001, and broken candidate rejection):
//   1. Explicit 32B empty NPAC mount -> populated 4-node NEF1 NPAC mount -> corrupted candidate rollback.
//   2. Live P21 Group-6 script ops: PresentationScene spawn, TweenEngine WorldVisual + UIUnscaled,
//      SpriteExtractor draw, 4-node NEF1 VfxCpuEffectInstance play, receipts.
//   3. Atomic fixed-step rollback on illegal FixedUpdate clock write (zero partial mutation) + clean retry.
//   4. Live offscreen RenderTexture + real RmlUi 6.1 <nova-view> DOM rendering on kScreenCanvasId.
//   5. Zero-delta RenderFrame() redraw deduplication & manual pause isolation (World frozen, UI continues).
//   6. Document close/reopen stale-ticket rejection (StaleLease) & GPU fence lease return to 0.
//   7. TD-019 per-material pipeline registration + OnDeviceLost() stale rejection + RebindDevice() recovery.
//   8. P22 QualityTierController honest GpuUnavailable 60-frame window + zero-leak Shutdown().
//
// Strictly zero-STL (ADR-0012).

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

int g_failures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        printf("FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define P23_E2E_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

constexpr uint64_t kFourNodeEffectGuid = UINT64_C(0xAB00000000000001);
constexpr uint64_t kProjectSpriteTexGuid = UINT64_C(0xAA00000000000001);

bool ReadWholeFile(const char* path, AllocatorContext alloc, Array<uint8_t>& out) noexcept {
    out = Array<uint8_t>(alloc);
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    FILE* f = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return false;
    }
#else
    f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
#endif
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    if (sz == 0) {
        fclose(f);
        return true;
    }
    if (!out.Reserve(static_cast<size_t>(sz))) {
        fclose(f);
        return false;
    }
    for (long i = 0; i < sz; ++i) {
        const int ch = fgetc(f);
        if (ch == EOF || !out.TryPushBack(static_cast<uint8_t>(ch))) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return out.Size() == static_cast<size_t>(sz);
}

void WriteLe16(Array<uint8_t>& dst, uint16_t v) noexcept {
    (void)dst.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void WriteLe32(Array<uint8_t>& dst, uint32_t v) noexcept {
    (void)dst.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

void WriteLe64(Array<uint8_t>& dst, uint64_t v) noexcept {
    WriteLe32(dst, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    WriteLe32(dst, static_cast<uint32_t>(v >> 32u));
}

// Builds canonical 32-byte empty NPAC v1 header (matching P00/P01/P09 golden SHA-256).
Array<uint8_t> BuildEmptyNpac32(AllocatorContext alloc) noexcept {
    Array<uint8_t> out(alloc);
    (void)out.Reserve(32u);
    WriteLe32(out, kNpacMagic);
    WriteLe16(out, kNpacMajorV1);
    WriteLe16(out, kNpacMinorV1);
    WriteLe32(out, 0u); // featureFlags
    WriteLe32(out, 0u); // recordCount
    WriteLe32(out, 0u); // edgeCount
    WriteLe32(out, 0u); // rootCount
    WriteLe64(out, 0u); // totalPayloadBytes
    return out;
}

// Builds a minimal valid 1-record NRG1 NPAC v1 for standalone runs without CLI cooked artifacts.
bool BuildFallbackNrg1Npac(AllocatorContext alloc, uint64_t texGuid, Array<uint8_t>& outCat,
                           Array<uint8_t>& outPayload) noexcept {
    outPayload = Array<uint8_t>(alloc);
    // NRG1 header (16B): magic "NRG1", version=1, reserved=0, width=2, height=2, format=1(RGBA8), flags=0, reserved=0 + 16B pixels.
    (void)outPayload.TryPushBack('N');
    (void)outPayload.TryPushBack('R');
    (void)outPayload.TryPushBack('G');
    (void)outPayload.TryPushBack('1');
    WriteLe16(outPayload, 1u);
    WriteLe16(outPayload, 0u);
    WriteLe16(outPayload, 2u);
    WriteLe16(outPayload, 2u);
    WriteLe16(outPayload, 1u);
    WriteLe16(outPayload, 0u);
    for (uint32_t i = 0u; i < 4u; ++i) {
        (void)outPayload.TryPushBack(64u);
        (void)outPayload.TryPushBack(180u);
        (void)outPayload.TryPushBack(255u);
        (void)outPayload.TryPushBack(255u);
    }
    const LayoutDigest32 sha = ComputeSha256(outPayload.AsSpan());

    outCat = Array<uint8_t>(alloc);
    WriteLe32(outCat, kNpacMagic);
    WriteLe16(outCat, kNpacMajorV1);
    WriteLe16(outCat, kNpacMinorV1);
    WriteLe32(outCat, 0u);
    WriteLe32(outCat, 1u); // recordCount
    WriteLe32(outCat, 0u); // edgeCount
    WriteLe32(outCat, 1u); // rootCount
    WriteLe64(outCat, static_cast<uint64_t>(outPayload.Size()));
    // 80B record
    WriteLe64(outCat, texGuid);
    WriteLe32(outCat, 0u); // variant
    WriteLe16(outCat, static_cast<uint16_t>(PresentationAssetKind::Nrg1Texture));
    WriteLe16(outCat, 1u); // bodyVersion
    WriteLe64(outCat, 1u); // contentVersion
    WriteLe64(outCat, 0u); // payloadOffset
    WriteLe32(outCat, static_cast<uint32_t>(outPayload.Size()));
    WriteLe32(outCat, 0u); // edgeStart
    WriteLe32(outCat, 0u); // edgeCount
    WriteLe32(outCat, 0u); // reserved
    for (size_t i = 0u; i < 32u; ++i) {
        (void)outCat.TryPushBack(sha.bytes[i]);
    }
    // Root index 0
    WriteLe32(outCat, 0u);
    return outCat.Size() == 32u + 80u + 4u;
}

// Live IScriptHost2D driving P21 Group-6 presentation commands on real Runtime2DApp steps.
class LivePresentationScriptHost final : public IScriptHost2D {
public:
    enum class Mode : uint8_t {
        Idle = 0u,
        EmitFullPresentationBatch = 1u,
        EmitFaultyFixedClockWriteRollback = 2u,
        EmitSingleSceneRetry = 3u,
    };

    Mode mode = Mode::Idle;
    bool hasFourNodeEffect = false;
    uint32_t lastObservedErrorOpIndex = 0u;
    ErrorCode lastObservedErrorCode = ErrorCode::Ok;
    uint64_t lastQueriedReceiptId = 0u;
    bool lastReceiptAckOk = false;

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
        outCount = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }

    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5032334532450001); }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (mode == Mode::Idle) {
            return Result<void>::Success();
        }
        if (mode == Mode::EmitFullPresentationBatch) {
            // 1. Spawn a PresentationScene prefab node.
            ScriptPresentationCmd spawn{};
            spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
            spawn.assetGuid = UINT64_C(0x1111222233334444);
            spawn.uuidHigh = 1u;
            spawn.uuidLow = 101u;
            spawn.f0 = 120.0f;
            spawn.f1 = 96.0f;
            spawn.f2 = 1.0f;
            spawn.f3 = 1.0f;
            Result<uint32_t> nodeRef = world.StagePresentationCommand(spawn);
            if (nodeRef.IsErr()) {
                return nodeRef.GetError();
            }

            // 2. Submit a WorldVisual tween on that node.
            ScriptPresentationCmd twWorld{};
            twWorld.opcode = ScriptUnifiedOpCode::PresTweenSequence;
            twWorld.targetLocalRef = nodeRef.Value();
            twWorld.keyA = 10u;
            twWorld.keyB = 1u;
            twWorld.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::VisualFrame);
            twWorld.f0 = 0.0f;
            twWorld.f1 = 100.0f;
            twWorld.f2 = 0.5f;
            Result<uint32_t> twWorldRes = world.StagePresentationCommand(twWorld);
            if (twWorldRes.IsErr()) {
                return twWorldRes.GetError();
            }

            // 3. Submit a UIUnscaled tween (must continue while world is manually paused).
            ScriptPresentationCmd twUi{};
            twUi.opcode = ScriptUnifiedOpCode::PresTweenSequence;
            twUi.targetLocalRef = nodeRef.Value();
            twUi.keyA = 11u;
            twUi.keyB = 2u;
            twUi.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::UiUnscaled);
            twUi.f0 = 1.0f;
            twUi.f1 = 2.0f;
            twUi.f2 = 0.5f;
            Result<uint32_t> twUiRes = world.StagePresentationCommand(twUi);
            if (twUiRes.IsErr()) {
                return twUiRes.GetError();
            }

            // 4. Bind a SpriteExtractor draw using our registered project texture.
            ScriptPresentationCmd spr{};
            spr.opcode = ScriptUnifiedOpCode::PresSpriteBind;
            spr.targetLocalRef = nodeRef.Value();
            spr.assetGuid = kProjectSpriteTexGuid;
            spr.keyA = 20u;
            spr.f0 = 200.0f;
            spr.f1 = 160.0f;
            spr.f2 = 1.0f;
            spr.f3 = 1.0f;
            Result<uint32_t> sprRes = world.StagePresentationCommand(spr);
            if (sprRes.IsErr()) {
                return sprRes.GetError();
            }

            // 5. Play the 4-node NEF1 effect (ab00000000000001) when loaded from cooked NPAC.
            if (hasFourNodeEffect) {
                ScriptPresentationCmd vfx{};
                vfx.opcode = ScriptUnifiedOpCode::PresEffectPlay;
                vfx.targetLocalRef = nodeRef.Value();
                vfx.assetGuid = kFourNodeEffectGuid;
                vfx.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::VisualFrame);
                vfx.f0 = 320.0f;
                vfx.f1 = 192.0f;
                vfx.f2 = 1.0f;
                Result<uint32_t> vfxRes = world.StagePresentationCommand(vfx);
                if (vfxRes.IsErr()) {
                    return vfxRes.GetError();
                }
            }
            return Result<void>::Success();
        }
        if (mode == Mode::EmitFaultyFixedClockWriteRollback) {
            // Stage a valid node spawn FIRST, then attempt an illegal FixedUpdate clock mutation!
            ScriptPresentationCmd spawn{};
            spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
            spawn.assetGuid = UINT64_C(0x1111222233334444);
            spawn.uuidHigh = 1u;
            spawn.uuidLow = 202u;
            spawn.f0 = 50.0f;
            spawn.f1 = 50.0f;
            spawn.f2 = 1.0f;
            spawn.f3 = 1.0f;
            Result<uint32_t> ref = world.StagePresentationCommand(spawn);
            if (ref.IsErr()) {
                return ref.GetError();
            }

            ScriptPresentationCmd badClock{};
            badClock.opcode = ScriptUnifiedOpCode::PresTimeSetRate;
            badClock.targetLocalRef = ref.Value();
            badClock.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::SimulationFixed);
            badClock.f0 = 2.0f;
            Result<uint32_t> badRes = world.StagePresentationCommand(badClock);
            if (badRes.IsErr()) {
                const nova::presentation::contract::FirstError fe = world.FirstErrorRecord();
                lastObservedErrorOpIndex = fe.opIndex;
                lastObservedErrorCode = badRes.Code();
                return badRes.GetError();
            }
            return Result<void>::Failure(
                Error{ErrorCode::InternalError, StringView("P23.E2E"), StringView("expected fixed clock rejection"), 99u});
        }
        if (mode == Mode::EmitSingleSceneRetry) {
            // Verify querying & acknowledging receipt #1 from the committed step 1 batch works live.
            Result<nova::presentation::contract::CommandReceipt> r1 = world.QueryPresentationReceipt(1u);
            if (r1.IsOk()) {
                lastQueriedReceiptId = r1.Value().requestId;
                lastReceiptAckOk = world.AcknowledgePresentationReceipt(1u).IsOk();
            }
            ScriptPresentationCmd spawn{};
            spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
            spawn.assetGuid = UINT64_C(0x1111222233334444);
            spawn.uuidHigh = 1u;
            spawn.uuidLow = 303u;
            spawn.f0 = 260.0f;
            spawn.f1 = 140.0f;
            spawn.f2 = 1.0f;
            spawn.f3 = 1.0f;
            Result<uint32_t> ref = world.StagePresentationCommand(spawn);
            return ref.IsOk() ? Result<void>::Success() : ref.GetError();
        }
        return Result<void>::Success();
    }
};

constexpr const char* kNovaViewWindowRml =
    "<rml>\n"
    "<head><title>P23 Live NovaView</title></head>\n"
    "<body style=\"width: 640px; height: 384px;\">\n"
    "  <nova-view id=\"nv_rt\" view-key=\"rt_preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 16px; top: 16px; width: 128px; height: 128px; pointer-events: auto;\"/>\n"
    "  <nova-view id=\"nv_ui\" view-key=\"ui_badge\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 160px; top: 16px; width: 96px; height: 96px; pointer-events: auto;\"/>\n"
    "</body>\n"
    "</rml>\n";

} // namespace

int main(int argc, char** argv) {
    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        printf("FAIL: NullDevice::Create failed\n");
        return 1;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    LivePresentationScriptHost scriptHost{};
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = device.Get();
    cfg.scriptHost = &scriptHost;
    cfg.gameId = StringView("p23_live_e2e");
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

    Result<void> initRes = app.Initialize(cfg);
    P23_E2E_CHECK(initRes.IsOk());
    if (initRes.IsErr()) {
        printf("FAIL: Runtime2DApp::Initialize failed (%s)\n", initRes.GetError().message.Data());
        return 1;
    }

    // ------------------------------------------------------------------------
    // 1. NPAC Catalog Mount: Explicit Empty -> Populated (4-node NEF1) -> Corrupted Reject
    // ------------------------------------------------------------------------
    Array<uint8_t> emptyNpac = BuildEmptyNpac32(alloc);
    PresentationMountOptions emptyOpts{};
    emptyOpts.explicitEmptyCatalog = true;
    Result<void> emptyMountRes = MountRuntimePresentationCatalog(app, emptyNpac.AsSpan(), {}, emptyOpts);
    if (emptyMountRes.IsErr()) {
        printf("DIAG emptyMountRes err code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(emptyMountRes.Code()),
               emptyMountRes.GetError().position, static_cast<int>(emptyMountRes.GetError().message.Size()),
               emptyMountRes.GetError().message.Data() ? emptyMountRes.GetError().message.Data() : "");
    }
    P23_E2E_CHECK(emptyMountRes.IsOk());

    RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.initialized);
    P23_E2E_CHECK(tel.catalogMounted);
    P23_E2E_CHECK(tel.explicitEmptyCatalog);
    P23_E2E_CHECK(tel.catalogMountEpoch == 1u);

    Array<uint8_t> popCat(alloc);
    Array<uint8_t> popPayload(alloc);
    bool loadedExternalFourNode = false;
    if (argc >= 3 && ReadWholeFile(argv[1], alloc, popCat) && ReadWholeFile(argv[2], alloc, popPayload)) {
        loadedExternalFourNode = true;
    } else {
        P23_E2E_CHECK(BuildFallbackNrg1Npac(alloc, kProjectSpriteTexGuid, popCat, popPayload));
    }

    PresentationMountOptions popOpts{};
    popOpts.explicitEmptyCatalog = false;
    Result<void> popMount = MountRuntimePresentationCatalog(app, popCat.AsSpan(), popPayload.AsSpan(), popOpts);
    if (popMount.IsErr()) {
        printf("DIAG popMount err code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(popMount.Code()),
               popMount.GetError().position, static_cast<int>(popMount.GetError().message.Size()),
               popMount.GetError().message.Data() ? popMount.GetError().message.Data() : "");
    }
    P23_E2E_CHECK(popMount.IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.catalogMounted && !tel.explicitEmptyCatalog);
    P23_E2E_CHECK(tel.catalogMountEpoch == 2u);
    P23_E2E_CHECK(tel.catalogRecordCount >= 1u);
    if (loadedExternalFourNode) {
        P23_E2E_CHECK(tel.decodedNef1Count >= 1u);
        scriptHost.hasFourNodeEffect = true;
    }

    // Corrupt a payload byte -> candidate mount MUST fail while keeping epoch 2 active intact!
    if (!popPayload.IsEmpty()) {
        Array<uint8_t> badPayload(alloc);
        P23_E2E_CHECK(badPayload.Reserve(popPayload.Size()));
        for (size_t i = 0u; i < popPayload.Size(); ++i) {
            P23_E2E_CHECK(badPayload.TryPushBack(popPayload.Data()[i]));
        }
        badPayload.Data()[badPayload.Size() - 1u] ^= 0x5Au;
        Result<void> badMount = MountRuntimePresentationCatalog(app, popCat.AsSpan(), badPayload.AsSpan(), popOpts);
        P23_E2E_CHECK(badMount.IsErr());
        const RuntimePresentationTelemetry afterBad = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(afterBad.catalogMountEpoch == 2u);
        P23_E2E_CHECK(afterBad.decodedNef1Count == tel.decodedNef1Count);
    }

    // Register a live project RGBA8 sprite texture so SpriteExtractor resolves kProjectSpriteTexGuid cleanly.
    uint8_t texPixels[4u * 4u * 4u]{};
    for (size_t i = 0u; i < sizeof(texPixels); i += 4u) {
        texPixels[i + 0u] = 240u;
        texPixels[i + 1u] = 160u;
        texPixels[i + 2u] = 64u;
        texPixels[i + 3u] = 255u;
    }
    P23_E2E_CHECK(app.RegisterProjectTextureRGBA8(kProjectSpriteTexGuid, 4u, 4u,
                                                  Span<const uint8_t>(texPixels, sizeof(texPixels)), false)
                      .IsOk());

    // ------------------------------------------------------------------------
    // 2. Live P21 Group-6 Script Ops + Atomic Step Rollback & Retry
    // ------------------------------------------------------------------------
    scriptHost.mode = LivePresentationScriptHost::Mode::EmitFullPresentationBatch;
    Result<void> step1Res = app.StepFixedTicks(1u);
    if (step1Res.IsErr()) {
        printf("DIAG step1 err code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(step1Res.Code()),
               step1Res.GetError().position, static_cast<int>(step1Res.GetError().message.Size()),
               step1Res.GetError().message.Data() ? step1Res.GetError().message.Data() : "");
    }
    P23_E2E_CHECK(step1Res.IsOk());

    const uint64_t expectedStep1Ops = scriptHost.hasFourNodeEffect ? 5u : 4u;
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.committedPresentationBatches == 1u);
    P23_E2E_CHECK(tel.committedPresentationOps == expectedStep1Ops);
    P23_E2E_CHECK(tel.presentationSceneNodeCount == 1u);
    P23_E2E_CHECK(tel.activeSpriteDraws == 1u);
    P23_E2E_CHECK(tel.activeReceipts == expectedStep1Ops);
    if (scriptHost.hasFourNodeEffect) {
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    }
    const uint64_t fpAfterStep1 = tel.logicFingerprint;

    // Faulty step: stages 1 valid op then illegal FixedUpdate clock write -> atomic rollback!
    scriptHost.mode = LivePresentationScriptHost::Mode::EmitFaultyFixedClockWriteRollback;
    Result<void> badStep = app.StepFixedTicks(1u);
    P23_E2E_CHECK(badStep.IsErr());
    P23_E2E_CHECK(scriptHost.lastObservedErrorCode == ErrorCode::InvalidState);
    P23_E2E_CHECK(scriptHost.lastObservedErrorOpIndex == 2u);
    P23_E2E_CHECK(app.RolledBackStepCount() == 1u);
    app.ClearLastError();

    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.committedPresentationBatches == 1u);
    P23_E2E_CHECK(tel.committedPresentationOps == expectedStep1Ops);
    P23_E2E_CHECK(tel.presentationSceneNodeCount == 1u);
    P23_E2E_CHECK(tel.logicFingerprint == fpAfterStep1);

    // Clean retry step after rollback: commits once & queries/acks receipt #1.
    scriptHost.mode = LivePresentationScriptHost::Mode::EmitSingleSceneRetry;
    P23_E2E_CHECK(app.StepFixedTicks(1u).IsOk());
    P23_E2E_CHECK(scriptHost.lastQueriedReceiptId == 1u);
    P23_E2E_CHECK(scriptHost.lastReceiptAckOk);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.committedPresentationBatches == 2u);
    P23_E2E_CHECK(tel.committedPresentationOps == expectedStep1Ops + 1u);
    P23_E2E_CHECK(tel.presentationSceneNodeCount == 2u);
    P23_E2E_CHECK(tel.activeReceipts == expectedStep1Ops); // +1 added, #1 acknowledged

    scriptHost.mode = LivePresentationScriptHost::Mode::Idle;

    // ------------------------------------------------------------------------
    // 3. Live Offscreen RenderTexture + Real RmlUi 6.1 <nova-view> DOM Rendering
    // ------------------------------------------------------------------------
    Result<uint32_t> rtSlot = CreateRuntimeOffscreenTarget(app, 128u, 128u);
    P23_E2E_CHECK(rtSlot.IsOk() && rtSlot.Value() >= 1u);

    UiSlotMountDesc uiSlots[2]{};
    uiSlots[0].viewKey = StringView("rt_preview");
    uiSlots[0].targetSlot = rtSlot.IsOk() ? rtSlot.Value() : 1u;
    uiSlots[0].worldSpaceSource = true;
    uiSlots[0].ownedByDocument = false;
    uiSlots[0].interactive = true;
    uiSlots[0].sourceWidth = 128.0f;
    uiSlots[0].sourceHeight = 128.0f;

    uiSlots[1].viewKey = StringView("ui_badge");
    uiSlots[1].targetSlot = 0u;
    uiSlots[1].sourceInstanceId = 77u;
    uiSlots[1].worldSpaceSource = false;
    uiSlots[1].ownedByDocument = true;
    uiSlots[1].interactive = true;
    uiSlots[1].sourceWidth = 96.0f;
    uiSlots[1].sourceHeight = 96.0f;

    Result<uint32_t> docGen1 = MountRuntimeUiPresentationDocument(app, 1u, Span<const UiSlotMountDesc>(uiSlots, 2u));
    P23_E2E_CHECK(docGen1.IsOk() && docGen1.Value() >= 1u);

    P23_E2E_CHECK(app.PushUiWindow(StringView("pres_view"), StringView(kNovaViewWindowRml), UiLayerMode::Overlay).IsOk());

    // Advance several realtime frames so WorldVisual + UIUnscaled clocks, TweenEngine, 4-node NEF1 VFX,
    // SpriteExtractor, and RmlUi <nova-view> all execute live!
    for (int f = 0; f < 4; ++f) {
        (void)device->WaitIdle();
        Result<void> adv = app.AdvanceFrame(1.0 / 60.0);
        if (adv.IsErr()) {
            printf("DIAG adv[%d] err code=%u pos=%u msg=%.*s\n", f, static_cast<unsigned>(adv.Code()),
                   adv.GetError().position, static_cast<int>(adv.GetError().message.Size()),
                   adv.GetError().message.Data() ? adv.GetError().message.Data() : "");
        }
        P23_E2E_CHECK(adv.IsOk());
    }

    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.worldVisualAdvances >= 4u);
    P23_E2E_CHECK(tel.uiUnscaledAdvances >= 4u);
    P23_E2E_CHECK(tel.activeTweenRoots >= 2u);
    P23_E2E_CHECK(tel.tweenStepsExecuted >= 4u);
    P23_E2E_CHECK(tel.extractedSpriteSegments >= 1u);
    P23_E2E_CHECK(tel.activeLogicalRenderTextures == 1u);
    P23_E2E_CHECK(tel.uiNovaViewRegistered);
    P23_E2E_CHECK(tel.uiMountedDocuments == 1u);
    P23_E2E_CHECK(tel.uiNovaViewRenderCallbacks >= 8u); // 2 <nova-view> elements x 4 frames
    P23_E2E_CHECK(tel.uiSlotDrawsLastFrame >= 2u);
    if (scriptHost.hasFourNodeEffect) {
        P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);
        P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);
    }

    // ------------------------------------------------------------------------
    // 4. Zero-Delta Redraw Deduplication & Manual Pause Clock Domain Isolation
    // ------------------------------------------------------------------------
    const uint64_t worldBeforeRedraw = tel.worldVisualAdvances;
    const uint64_t uiBeforeRedraw = tel.uiUnscaledAdvances;
    const uint64_t tweenBeforeRedraw = tel.tweenStepsExecuted;
    const uint64_t redrawBefore = tel.redrawSkippedAdvances;

    (void)device->WaitIdle();
    P23_E2E_CHECK(app.RenderFrame().IsOk());
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.RenderFrame().IsOk());

    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.redrawSkippedAdvances == redrawBefore + 2u);
    P23_E2E_CHECK(tel.worldVisualAdvances == worldBeforeRedraw);
    P23_E2E_CHECK(tel.uiUnscaledAdvances == uiBeforeRedraw);
    P23_E2E_CHECK(tel.tweenStepsExecuted == tweenBeforeRedraw);

    // Manual pause: WorldVisual stays FROZEN while UIUnscaled continues advancing!
    app.SetPaused(true);
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.worldVisualAdvances == worldBeforeRedraw);
    P23_E2E_CHECK(tel.uiUnscaledAdvances == uiBeforeRedraw + 2u);
    app.SetPaused(false);

    // ------------------------------------------------------------------------
    // 5. Document Close/Reopen Stale-Ticket Rejection & Pre-Loss Ticket Preparation
    // ------------------------------------------------------------------------
    Result<UiSlotAsyncTicketHandle> ticket1 = SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u, 1u);
    P23_E2E_CHECK(ticket1.IsOk() && ticket1.Value().IsValid());
    P23_E2E_CHECK(ticket1.Value().bindingGeneration >= 1u);
    P23_E2E_CHECK(ticket1.Value().deviceEpoch >= 1u);

    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u, 10u).IsOk());
    Result<uint32_t> docGen2 = MountRuntimeUiPresentationDocument(app, 1u, Span<const UiSlotMountDesc>(uiSlots, 2u));
    P23_E2E_CHECK(docGen2.IsOk() && docGen2.Value() > docGen1.Value());

    // Old ticket from docGen1 MUST be rejected on reopened docGen2!
    Result<void> staleDeliver = DeliverRuntimeUiSlotAsyncTicket(app, ticket1.Value(), 777u);
    P23_E2E_CHECK(staleDeliver.IsErr());
    P23_E2E_CHECK(staleDeliver.Code() == ErrorCode::StaleLease);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiStaleTicketsRejected >= 1u);

    // Keep docGen2 + offscreen RT <nova-view> mounted across OnDeviceLost() + RebindDevice(device2),
    // and submit an async ticket BEFORE device loss to verify deviceEpoch preservation & stale rejection!
    Result<UiSlotAsyncTicketHandle> preLossTicket = SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u, 1u);
    P23_E2E_CHECK(preLossTicket.IsOk() && preLossTicket.Value().IsValid());
    P23_E2E_CHECK(preLossTicket.Value().bindingGeneration >= 1u);
    P23_E2E_CHECK(preLossTicket.Value().deviceEpoch >= 1u);

    // ------------------------------------------------------------------------
    // 6. TD-019 Per-Material Pipeline + Device-Lost Rejection + Automatic RebindDevice Recovery
    // ------------------------------------------------------------------------
    MaterialPipelineDesc matDesc{};
    matDesc.materialSlotId = 7u;
    matDesc.pipeline = app.Renderer()->QuadAlphaPipeline();
    matDesc.blendMode = render::BlendMode2D::Alpha;
    matDesc.isMesh = false;
    matDesc.vsLayoutSha256 = ComputeSha256(Span<const uint8_t>(reinterpret_cast<const uint8_t*>("vs_layout_v1"), 12u));
    matDesc.fsLayoutSha256 = ComputeSha256(Span<const uint8_t>(reinterpret_cast<const uint8_t*>("fs_layout_v1"), 12u));
    matDesc.materialLayoutSha256 =
        ComputeSha256(Span<const uint8_t>(reinterpret_cast<const uint8_t*>("mat_layout_v1"), 13u));
    matDesc.materialId = StringView("mat.glow_p23");
    matDesc.passId = StringView("main_2d");
    P23_E2E_CHECK(RegisterRuntimeMaterialPipeline(app, matDesc).IsOk());

    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.materialActiveCount == 1u);
    P23_E2E_CHECK(tel.materialStaleCount == 0u);
    const uint32_t rtEpochBeforeLoss = tel.renderTextureDeviceEpoch;
    const uint32_t novaViewCbBeforeLoss = tel.uiNovaViewRenderCallbacks;
    const uint32_t staleRejectBeforeLoss = tel.uiStaleTicketsRejected;

    // Trigger real Runtime2DApp::OnDeviceLost()!
    app.OnDeviceLost();
    P23_E2E_CHECK(app.IsDeviceLost());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.materialActiveCount == 0u);
    P23_E2E_CHECK(tel.materialStaleCount == 1u);
    P23_E2E_CHECK(tel.renderTextureDeviceEpoch == rtEpochBeforeLoss + 1u);

    // Rebind onto a brand-new NullDevice WITHOUT manually calling RecoverRuntimePresentationAfterRebind!
    // Renderer2D::RebindDevice must pass activeDevice into OnLivePresentationDeviceRebound so active
    // offscreen RTs, <nova-view> targets, sprite caches, and CPU VFX instances recover automatically.
    Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
    Unique<NullDevice> device2 = std::move(dev2Res.Value());
    P23_E2E_CHECK(app.RebindDevice(device2.Get()).IsOk());
    P23_E2E_CHECK(!app.IsDeviceLost());

    // Pre-loss async ticket MUST be rejected with StaleLease after OnDeviceLost() + RebindDevice()!
    Result<void> preLossDeliver = DeliverRuntimeUiSlotAsyncTicket(app, preLossTicket.Value(), 888u);
    P23_E2E_CHECK(preLossDeliver.IsErr());
    P23_E2E_CHECK(preLossDeliver.Code() == ErrorCode::StaleLease);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiStaleTicketsRejected == staleRejectBeforeLoss + 1u);

    // Fresh post-recovery ticket MUST carry the bumped deviceEpoch and deliver cleanly!
    Result<UiSlotAsyncTicketHandle> postRecoveryTicket = SubmitRuntimeUiSlotAsyncTicket(app, 1u, 0u, 2u);
    P23_E2E_CHECK(postRecoveryTicket.IsOk() && postRecoveryTicket.Value().IsValid());
    P23_E2E_CHECK(postRecoveryTicket.Value().deviceEpoch > preLossTicket.Value().deviceEpoch);
    P23_E2E_CHECK(DeliverRuntimeUiSlotAsyncTicket(app, postRecoveryTicket.Value(), 999u).IsOk());

    // Render live frames on device2 WITHOUT manual RecoverRuntimePresentationAfterRebind:
    // both the offscreen RT Sample <nova-view> slot and Direct <nova-view> slot must render valid draws!
    (void)device2->WaitIdle();
    Result<void> postRebindAdv = app.AdvanceFrame(1.0 / 60.0);
    if (postRebindAdv.IsErr()) {
        printf("DIAG postRebindAdv err code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(postRebindAdv.Code()),
               postRebindAdv.GetError().position, static_cast<int>(postRebindAdv.GetError().message.Size()),
               postRebindAdv.GetError().message.Data() ? postRebindAdv.GetError().message.Data() : "");
    }
    P23_E2E_CHECK(postRebindAdv.IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeLogicalRenderTextures == 1u);
    P23_E2E_CHECK(tel.uiMountedDocuments == 1u);
    P23_E2E_CHECK(tel.uiNovaViewRenderCallbacks >= novaViewCbBeforeLoss + 2u);
    P23_E2E_CHECK(tel.uiSlotDrawsLastFrame >= 2u);
    P23_E2E_CHECK(tel.extractedSpriteSegments >= 1u);
    if (scriptHost.hasFourNodeEffect) {
        P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);
    }

    // Close document & complete GPU retire fence -> active UI leases MUST return to 0!
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u, 20u).IsOk());
    NotifyRuntimePresentationGpuFenceCompleted(app, 20u);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiMountedDocuments == 0u);
    P23_E2E_CHECK(tel.uiActiveLeases == 0u);

    P23_E2E_CHECK(RebindRuntimeMaterialPipeline(app, 7u, app.ActiveDeviceGeneration(),
                                                static_cast<uint32_t>(device2->GetEpoch()),
                                                app.Renderer()->QuadAlphaPipeline())
                      .IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.materialActiveCount == 1u);
    P23_E2E_CHECK(tel.materialStaleCount == 0u);

    // ------------------------------------------------------------------------
    // 7. Honest P22 Quality Telemetry (60-frame window -> GpuUnavailable, never fake 0ms)
    // ------------------------------------------------------------------------
    for (int f = 0; f < 64; ++f) {
        (void)device2->WaitIdle();
        P23_E2E_CHECK(app.RenderFrame().IsOk());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.extractedSpriteSegments >= 1u);
    P23_E2E_CHECK(tel.qualityEvaluatedWindows >= 1u);
    P23_E2E_CHECK(tel.qualityGpuUnavailableWindows == tel.qualityEvaluatedWindows);

    // ------------------------------------------------------------------------
    // 8. Clean Zero-Leak Teardown
    // ------------------------------------------------------------------------
    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device2.Reset();
    device.Reset();
    popCat.Reset();
    popPayload.Reset();
    emptyNpac.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);

    if (g_failures == 0) {
        printf("PASS nova_p23_live_runtime_e2e (4node=%d nef1=%u vfxQuads=%u spriteSegs=%u novaViewCb=%u qWin=%u/%u leaks=%zu)\n",
               scriptHost.hasFourNodeEffect ? 1 : 0, tel.decodedNef1Count, tel.extractedCpuVfxQuads,
               tel.extractedSpriteSegments, tel.uiNovaViewRenderCallbacks, tel.qualityGpuUnavailableWindows,
               tel.qualityEvaluatedWindows, heapAlloc.ActiveBytes());
        return 0;
    }
    printf("FAIL nova_p23_live_runtime_e2e (%d failures)\n", g_failures);
    return 1;
}
