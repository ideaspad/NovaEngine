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
//   9. Wave 1 behavioral regressions (isolated live Runtime2DApp instances, zero leaks each):
//      - TD-024 / P0-01: VFX plan Shared<Nef1Plan> lease across corrupt/valid catalog swap, RebindDevice,
//                        0-byte empty & 32B zero-record NPAC clear.
//      - TD-028 / P1-05: Cross-step VFX identity, playGeneration check, stale replay rejection, 45-cycle reclamation.
//      - TD-029 / P1-06: Frame-rate independent UI particle timing (30/60/120 FPS + world pause + 0-dt redraw).
//      - TD-026 / P1-02: Fail-closed dispatch (UnsupportedPlatform) + real Material/Tween/UI ops.
//      - TD-027 / P1-03: 64-slot receipt saturation protection, ack release, duplicate-ack rejection & snapshot enum.
//      - TD-030: Multi-window same view-key ("preview") isolation & deferred hit-snapshot publish on render failure.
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

constexpr const char* kCharWinPreviewRml =
    "<rml>\n"
    "<head><title>TD-030 Char Window</title></head>\n"
    "<body style=\"width: 640px; height: 384px;\">\n"
    "  <nova-view id=\"nv_char\" view-key=\"preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 16px; top: 16px; width: 96px; height: 96px; pointer-events: auto;\"/>\n"
    "</body>\n"
    "</rml>\n";

constexpr const char* kShopWinPreviewRml =
    "<rml>\n"
    "<head><title>TD-030 Shop Window</title></head>\n"
    "<body style=\"width: 640px; height: 384px;\">\n"
    "  <nova-view id=\"nv_shop\" view-key=\"preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 160px; top: 16px; width: 64px; height: 64px; pointer-events: auto;\"/>\n"
    "</body>\n"
    "</rml>\n";

uint32_t ReadLe32At(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

uint64_t ReadLe64At(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadLe32At(p)) | (static_cast<uint64_t>(ReadLe32At(p + 4u)) << 32u);
}

void WriteLe64At(uint8_t* p, uint64_t v) noexcept {
    for (uint32_t b = 0u; b < 8u; ++b) {
        p[b] = static_cast<uint8_t>((v >> (b * 8u)) & 0xFFu);
    }
}

// Clones a valid NPAC v1 catalog and bumps every record's contentVersion by +1 to produce
// a distinct valid replacement catalog (plan B) sharing the same verified payload blob.
bool CloneNpacBumpContentVersion(AllocatorContext alloc, Span<const uint8_t> srcCat,
                                 Array<uint8_t>& outCat) noexcept {
    outCat = Array<uint8_t>(alloc);
    if (srcCat.Size() < 32u || !outCat.Reserve(srcCat.Size())) {
        return false;
    }
    for (size_t i = 0u; i < srcCat.Size(); ++i) {
        if (!outCat.TryPushBack(srcCat.Data()[i])) {
            return false;
        }
    }
    const uint32_t recordCount = ReadLe32At(outCat.Data() + 12u);
    const size_t minBytes = 32u + static_cast<size_t>(recordCount) * 80u;
    if (outCat.Size() < minBytes) {
        return false;
    }
    for (uint32_t r = 0u; r < recordCount; ++r) {
        uint8_t* rec = outCat.Data() + 32u + static_cast<size_t>(r) * 80u;
        const uint64_t oldVer = ReadLe64At(rec + 16u);
        WriteLe64At(rec + 16u, oldVer + 1u);
    }
    return true;
}

ScriptPresentationCmd MakePrefabCmd(uint64_t uuidLow) noexcept {
    ScriptPresentationCmd cmd{};
    cmd.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
    cmd.assetGuid = UINT64_C(0x1111222233334444);
    cmd.uuidHigh = 1u;
    cmd.uuidLow = uuidLow;
    cmd.f0 = 64.0f;
    cmd.f1 = 64.0f;
    cmd.f2 = 1.0f;
    cmd.f3 = 1.0f;
    return cmd;
}

ScriptPresentationCmd MakeEffectPlayCmd(uint64_t effectGuid,
                                        nova::presentation::contract::ClockDomain clockDom,
                                        float x, float y) noexcept {
    ScriptPresentationCmd cmd{};
    cmd.opcode = ScriptUnifiedOpCode::PresEffectPlay;
    cmd.assetGuid = effectGuid;
    cmd.targetLocalRef = 0u;
    cmd.u32A = static_cast<uint32_t>(clockDom);
    cmd.f0 = x;
    cmd.f1 = y;
    cmd.f2 = 1.0f;
    return cmd;
}

// Configurable zero-STL IScriptHost2D for Wave 1 behavioral regression suites.
class FlexPresentationScriptHost final : public IScriptHost2D {
public:
    static constexpr size_t kMaxQueued = 80u;

    ScriptPresentationCmd queuedCmds[kMaxQueued]{};
    uint32_t queuedCount = 0u;
    uint32_t stagedRefs[kMaxQueued]{};
    uint32_t stagedOkCount = 0u;
    ErrorCode lastStageError = ErrorCode::Ok;

    uint64_t queryIds[kMaxQueued]{};
    uint32_t queryCount = 0u;
    nova::presentation::contract::CommandReceipt queryResults[kMaxQueued]{};
    bool queryFound[kMaxQueued]{};

    uint64_t ackIds[kMaxQueued]{};
    uint32_t ackCount = 0u;
    bool ackOk[kMaxQueued]{};

    bool captureActiveReceipts = false;
    uint32_t activeReceiptCount = 0u;
    IScriptWorldContext::PresentationReceiptSummary activeReceipts[64]{};

    void ResetQueues() noexcept {
        queuedCount = 0u;
        stagedOkCount = 0u;
        lastStageError = ErrorCode::Ok;
        queryCount = 0u;
        ackCount = 0u;
        captureActiveReceipts = false;
        activeReceiptCount = 0u;
    }

    bool PushCmd(const ScriptPresentationCmd& cmd) noexcept {
        if (queuedCount >= kMaxQueued) {
            return false;
        }
        queuedCmds[queuedCount++] = cmd;
        return true;
    }

    bool PushQuery(uint64_t reqId) noexcept {
        if (queryCount >= kMaxQueued) {
            return false;
        }
        queryIds[queryCount++] = reqId;
        return true;
    }

    bool PushAck(uint64_t reqId) noexcept {
        if (ackCount >= kMaxQueued) {
            return false;
        }
        ackIds[ackCount++] = reqId;
        return true;
    }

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
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5032334532450002); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (captureActiveReceipts) {
            activeReceiptCount = world.ActivePresentationReceiptCount();
            const uint32_t cap = activeReceiptCount < 64u ? activeReceiptCount : 64u;
            for (uint32_t i = 0u; i < cap; ++i) {
                (void)world.ReadActivePresentationReceiptAt(i, activeReceipts[i]);
            }
        }
        for (uint32_t i = 0u; i < queryCount; ++i) {
            Result<nova::presentation::contract::CommandReceipt> r = world.QueryPresentationReceipt(queryIds[i]);
            queryFound[i] = r.IsOk();
            queryResults[i] = r.IsOk() ? r.Value() : nova::presentation::contract::CommandReceipt{};
        }
        for (uint32_t i = 0u; i < ackCount; ++i) {
            ackOk[i] = world.AcknowledgePresentationReceipt(ackIds[i]).IsOk();
        }
        stagedOkCount = 0u;
        lastStageError = ErrorCode::Ok;
        for (uint32_t i = 0u; i < queuedCount; ++i) {
            Result<uint32_t> ref = world.StagePresentationCommand(queuedCmds[i]);
            if (ref.IsErr()) {
                lastStageError = ref.Code();
                return ref.GetError();
            }
            stagedRefs[i] = ref.Value();
            ++stagedOkCount;
        }
        return Result<void>::Success();
    }
};

Result<void> InitTestRuntimeApp(AllocatorContext alloc, NullDevice* device, IScriptHost2D* host,
                                Runtime2DApp& app, const char* gameId, bool enableUi) noexcept {
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = device;
    cfg.scriptHost = host;
    cfg.gameId = StringView(gameId);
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
    return app.Initialize(cfg);
}

Result<void> StepFixedIdle(Runtime2DApp& app, NullDevice& dev, uint32_t ticks = 1u) noexcept {
    (void)dev.WaitIdle();
    return app.StepFixedTicks(ticks);
}

// ----------------------------------------------------------------------------
// Wave 1 Regression A: TD-024 / P0-01 (VFX Plan Lease Across Catalog Swap & Empty Clear)
// ----------------------------------------------------------------------------
void RunTd024VfxPlanLeaseTest(Span<const uint8_t> popCat, Span<const uint8_t> popPayload,
                              bool hasFourNode) noexcept {
    using namespace nova::presentation::contract;
    if (!hasFourNode) {
        return;
    }

    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> dev1Res = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(dev1Res.IsOk() && static_cast<bool>(dev1Res.Value()));
    if (dev1Res.IsErr()) {
        return;
    }
    Unique<NullDevice> device1 = std::move(dev1Res.Value());

    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device1.Get(), &host, app, "p23_td024", false).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    // 1. Mount populated catalog A and play 4-node NEF1 effect (plan A).
    PresentationMountOptions popOpts{};
    popOpts.explicitEmptyCatalog = false;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, popCat, popPayload, popOpts).IsOk());
    RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.decodedNef1Count >= 1u);
    const uint64_t epochA = tel.catalogMountEpoch;

    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 320.0f, 192.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device1).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(1u));
    P23_E2E_CHECK(host.PushAck(1u));
    P23_E2E_CHECK(StepFixedIdle(app, *device1).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::Ok);
    P23_E2E_CHECK(host.queryResults[0].resultHandle.IsValid());
    const uint64_t leaseVerA = host.queryResults[0].leaseVersion;
    P23_E2E_CHECK(leaseVerA >= 1u);

    host.ResetQueues();
    for (int f = 0; f < 3; ++f) {
        (void)device1->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // 2. Mount corrupted candidate -> MUST be rejected while plan A keeps playing intact.
    {
        Array<uint8_t> badPayload(alloc);
        P23_E2E_CHECK(badPayload.Reserve(popPayload.Size()));
        for (size_t i = 0u; i < popPayload.Size(); ++i) {
            P23_E2E_CHECK(badPayload.TryPushBack(popPayload.Data()[i]));
        }
        badPayload.Data()[badPayload.Size() - 1u] ^= 0x5Au;
        P23_E2E_CHECK(MountRuntimePresentationCatalog(app, popCat, badPayload.AsSpan(), popOpts).IsErr());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.catalogMountEpoch == epochA);
    P23_E2E_CHECK(tel.decodedNef1Count >= 1u);
    (void)device1->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // 3. Mount valid replacement catalog B (distinct contentVersion -> replaces decodedNef1Plans & bumps version).
    //    Old in-flight instance A MUST continue advancing, extracting quads, and survive RebindDevice without UAF!
    Array<uint8_t> catB(alloc);
    P23_E2E_CHECK(CloneNpacBumpContentVersion(alloc, popCat, catB));
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, catB.AsSpan(), popPayload, popOpts).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.catalogMountEpoch == epochA + 1u);
    P23_E2E_CHECK(tel.decodedNef1Count >= 1u);

    for (int f = 0; f < 2; ++f) {
        (void)device1->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // Survive OnDeviceLost + RebindDevice while pinned to plan A after catalog swap to B.
    app.OnDeviceLost();
    P23_E2E_CHECK(app.IsDeviceLost());
    Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
    Unique<NullDevice> device2 = std::move(dev2Res.Value());
    P23_E2E_CHECK(app.RebindDevice(device2.Get()).IsOk());
    P23_E2E_CHECK(!app.IsDeviceLost());

    for (int f = 0; f < 2; ++f) {
        (void)device2->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // Spawn new PresEffectPlay -> MUST bind to replacement catalog B (higher leaseVersion).
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 240.0f, 160.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device2).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(2u));
    P23_E2E_CHECK(host.PushAck(2u));
    P23_E2E_CHECK(StepFixedIdle(app, *device2).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::Ok);
    P23_E2E_CHECK(host.queryResults[0].resultHandle.IsValid());
    P23_E2E_CHECK(host.queryResults[0].leaseVersion > leaseVerA);

    host.ResetQueues();
    (void)device2->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 2u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // 4a. Mount explicit-empty 0-byte catalog -> new PresEffectPlay fails cleanly while in-flight keeps stepping.
    PresentationMountOptions emptyOpts{};
    emptyOpts.explicitEmptyCatalog = true;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, {}, {}, emptyOpts).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.explicitEmptyCatalog);
    P23_E2E_CHECK(tel.decodedNef1Count == 0u);

    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 100.0f, 100.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device2).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(3u));
    P23_E2E_CHECK(host.PushAck(3u));
    P23_E2E_CHECK(StepFixedIdle(app, *device2).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Failed);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::NotFound);
    P23_E2E_CHECK(!host.queryResults[0].resultHandle.IsValid());
    P23_E2E_CHECK(host.queryResults[0].IsConsistent());

    host.ResetQueues();
    (void)device2->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects >= 1u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // 4b. Mount explicit-empty 32B zero-record NPAC -> new PresEffectPlay fails cleanly; in-flight still safe.
    Array<uint8_t> emptyNpac32 = BuildEmptyNpac32(alloc);
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, emptyNpac32.AsSpan(), {}, emptyOpts).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.explicitEmptyCatalog);
    P23_E2E_CHECK(tel.decodedNef1Count == 0u);

    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 110.0f, 110.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device2).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(4u));
    P23_E2E_CHECK(host.PushAck(4u));
    P23_E2E_CHECK(StepFixedIdle(app, *device2).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Failed);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::NotFound);
    P23_E2E_CHECK(!host.queryResults[0].resultHandle.IsValid());
    P23_E2E_CHECK(host.queryResults[0].IsConsistent());

    host.ResetQueues();
    (void)device2->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects >= 1u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // Clean teardown -> pinned Shared<Nef1Plan> leases released with zero memory leaks.
    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device2.Reset();
    device1.Reset();
    catB.Reset();
    emptyNpac32.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
}

// ----------------------------------------------------------------------------
// Wave 1 Regression B: TD-028 / P1-05 (Cross-step VFX Identity, PlayGeneration & Slot Reclamation)
// ----------------------------------------------------------------------------
void RunTd028VfxIdentityAndReclamationTest(Span<const uint8_t> popCat, Span<const uint8_t> popPayload,
                                           bool hasFourNode) noexcept {
    using namespace nova::presentation::contract;
    if (!hasFourNode) {
        return;
    }

    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_td028", false).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    PresentationMountOptions popOpts{};
    popOpts.explicitEmptyCatalog = false;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, popCat, popPayload, popOpts).IsOk());

    // Step N: emit PresEffectPlay as op 1 -> instance A (receipt #1).
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 120.0f, 120.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    // Step N+1: query & ack receipt #1 (A), and emit PresEffectPlay as op 1 -> instance B (receipt #2).
    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(1u));
    P23_E2E_CHECK(host.PushAck(1u));
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 260.0f, 140.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].resultHandle.IsValid());
    const uint64_t instIdA = static_cast<uint64_t>(host.queryResults[0].resultHandle.slot);
    const uint32_t playGenA = host.queryResults[0].resultHandle.playGeneration;
    P23_E2E_CHECK(instIdA > 0u && playGenA > 0u);

    // Query & ack receipt #2 (B) -> verify distinct instanceId & playGeneration from A.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(2u));
    P23_E2E_CHECK(host.PushAck(2u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].resultHandle.IsValid());
    const uint64_t instIdB = static_cast<uint64_t>(host.queryResults[0].resultHandle.slot);
    const uint32_t playGenB = host.queryResults[0].resultHandle.playGeneration;
    P23_E2E_CHECK(instIdB != instIdA);
    P23_E2E_CHECK(playGenB != playGenA);

    host.ResetQueues();
    for (int f = 0; f < 2; ++f) {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 2u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);

    // Stop emission on B by B's instanceId & playGeneration -> A remains active & emitting.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(1001u))); // localRef 1 for ValidatePresentationCommand
    ScriptPresentationCmd stopB{};
    stopB.opcode = ScriptUnifiedOpCode::PresEffectStopEmission;
    stopB.targetLocalRef = 1u;
    stopB.keyA = instIdB;
    stopB.u32A = playGenB;
    stopB.flags = 1u;
    P23_E2E_CHECK(host.PushCmd(stopB));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(4u));
    P23_E2E_CHECK(host.PushAck(3u));
    P23_E2E_CHECK(host.PushAck(4u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::Ok);

    host.ResetQueues();
    for (int f = 0; f < 2; ++f) {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 2u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);

    // Release B -> B is reclaimed immediately while A is STILL active and emitting!
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(1002u)));
    ScriptPresentationCmd releaseB{};
    releaseB.opcode = ScriptUnifiedOpCode::PresEffectRelease;
    releaseB.targetLocalRef = 1u;
    releaseB.keyA = instIdB;
    releaseB.u32A = playGenB;
    P23_E2E_CHECK(host.PushCmd(releaseB));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(6u));
    P23_E2E_CHECK(host.PushAck(5u));
    P23_E2E_CHECK(host.PushAck(6u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::Ok);

    host.ResetQueues();
    for (int f = 0; f < 2; ++f) {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    }
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // Replay stale stop on released B (NotFound) and stale release on live A with wrong playGeneration (StaleLease).
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(1003u))); // receipt #7
    P23_E2E_CHECK(host.PushCmd(stopB));                // receipt #8 -> NotFound
    ScriptPresentationCmd wrongGenA{};
    wrongGenA.opcode = ScriptUnifiedOpCode::PresEffectRelease;
    wrongGenA.targetLocalRef = 1u;
    wrongGenA.keyA = instIdA;
    wrongGenA.u32A = playGenB; // wrong playGeneration for live A!
    P23_E2E_CHECK(host.PushCmd(wrongGenA));            // receipt #9 -> StaleLease
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(8u));
    P23_E2E_CHECK(host.PushQuery(9u));
    P23_E2E_CHECK(host.PushAck(7u));
    P23_E2E_CHECK(host.PushAck(8u));
    P23_E2E_CHECK(host.PushAck(9u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0] && host.queryFound[1]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Failed);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::NotFound);
    P23_E2E_CHECK(!host.queryResults[0].resultHandle.IsValid());
    P23_E2E_CHECK(host.queryResults[1].status == ReceiptStatus::Failed);
    P23_E2E_CHECK(host.queryResults[1].errorCode == ContractError::StaleLease);
    P23_E2E_CHECK(!host.queryResults[1].resultHandle.IsValid());

    // Live instance A MUST be completely unaffected by the stale replay.
    host.ResetQueues();
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // Release A cleanly.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(1004u))); // receipt #10
    ScriptPresentationCmd releaseA{};
    releaseA.opcode = ScriptUnifiedOpCode::PresEffectRelease;
    releaseA.targetLocalRef = 1u;
    releaseA.keyA = instIdA;
    releaseA.u32A = playGenA;
    P23_E2E_CHECK(host.PushCmd(releaseA));             // receipt #11
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(11u));
    P23_E2E_CHECK(host.PushAck(10u));
    P23_E2E_CHECK(host.PushAck(11u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 0u);

    // 45 play & release cycles -> verify activeCpuVfx slots are reclaimed and never grow unboundedly.
    uint64_t nextReqId = 12u;
    for (uint32_t cycle = 0u; cycle < 45u; ++cycle) {
        const uint64_t playReqId = nextReqId++;
        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 180.0f, 180.0f)));
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        tel = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
        if ((cycle % 10u) == 0u) {
            host.ResetQueues();
            (void)device->WaitIdle();
            P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        }

        host.ResetQueues();
        P23_E2E_CHECK(host.PushQuery(playReqId));
        P23_E2E_CHECK(host.PushAck(playReqId));
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
        P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
        const uint64_t cInstId = static_cast<uint64_t>(host.queryResults[0].resultHandle.slot);
        const uint32_t cPlayGen = host.queryResults[0].resultHandle.playGeneration;
        P23_E2E_CHECK(cInstId > 0u && cPlayGen > 0u);

        const uint64_t prefReqId = nextReqId++;
        const uint64_t relReqId = nextReqId++;
        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(2000u + static_cast<uint64_t>(cycle))));
        ScriptPresentationCmd relC{};
        relC.opcode = ScriptUnifiedOpCode::PresEffectRelease;
        relC.targetLocalRef = 1u;
        relC.keyA = cInstId;
        relC.u32A = cPlayGen;
        P23_E2E_CHECK(host.PushCmd(relC));
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        host.ResetQueues();
        P23_E2E_CHECK(host.PushQuery(relReqId));
        P23_E2E_CHECK(host.PushAck(prefReqId));
        P23_E2E_CHECK(host.PushAck(relReqId));
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
        P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
        tel = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 0u);
    }

    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 0u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles == 0u);
    P23_E2E_CHECK(tel.activeReceipts == 0u);

    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
}

// ----------------------------------------------------------------------------
// Wave 1 Regression C: TD-029 / P1-06 (Frame-Rate Independent UI Particle Timing)
// ----------------------------------------------------------------------------
struct UiVfxTimingSample {
    uint32_t midEffects = 0u;
    uint32_t midParticles = 0u;
    uint32_t midQuads = 0u;
    uint32_t endEffects = 0u;
    uint32_t endParticles = 0u;
    uint32_t endQuads = 0u;
    uint64_t worldAdvances = 0u;
    uint64_t uiAdvances = 0u;
    bool redrawStable = false;
};

UiVfxTimingSample RunSingleUiVfxTimingRun(Span<const uint8_t> popCat, Span<const uint8_t> popPayload,
                                          uint32_t fps, bool pauseWorld, bool checkRedraw) noexcept {
    using namespace nova::presentation::contract;
    UiVfxTimingSample sample{};

    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return sample;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_td029", false).IsOk());
    if (!app.IsInitialized()) {
        return sample;
    }

    PresentationMountOptions popOpts{};
    popOpts.explicitEmptyCatalog = false;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, popCat, popPayload, popOpts).IsOk());

    // Spawn UI-clock (ClockDomain::UiUnscaled) NEF1 effect.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::UiUnscaled, 320.0f, 192.0f)));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();

    if (pauseWorld) {
        app.SetPaused(true);
    }

    const double dt = 1.0 / static_cast<double>(fps);
    const uint32_t halfFrames = fps / 2u;
    for (uint32_t f = 0u; f < fps; ++f) {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(dt).IsOk());
        if (f + 1u == halfFrames) {
            const RuntimePresentationTelemetry midTel = QueryRuntimePresentationTelemetry(app);
            sample.midEffects = midTel.activeCpuVfxEffects;
            sample.midParticles = midTel.activeCpuVfxParticles;
            sample.midQuads = midTel.extractedCpuVfxQuads;
        }
    }

    const RuntimePresentationTelemetry endTel = QueryRuntimePresentationTelemetry(app);
    sample.endEffects = endTel.activeCpuVfxEffects;
    sample.endParticles = endTel.activeCpuVfxParticles;
    sample.endQuads = endTel.extractedCpuVfxQuads;
    sample.worldAdvances = endTel.worldVisualAdvances;
    sample.uiAdvances = endTel.uiUnscaledAdvances;

    if (checkRedraw) {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.RenderFrame().IsOk());
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.RenderFrame().IsOk());
        const RuntimePresentationTelemetry afterRedraw = QueryRuntimePresentationTelemetry(app);
        sample.redrawStable = (afterRedraw.redrawSkippedAdvances == endTel.redrawSkippedAdvances + 2u) &&
                              (afterRedraw.uiUnscaledAdvances == endTel.uiUnscaledAdvances) &&
                              (afterRedraw.activeCpuVfxEffects == endTel.activeCpuVfxEffects) &&
                              (afterRedraw.activeCpuVfxParticles == endTel.activeCpuVfxParticles) &&
                              (afterRedraw.extractedCpuVfxQuads == endTel.extractedCpuVfxQuads);
    }

    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
    return sample;
}

void RunTd029UiParticleTimingTest(Span<const uint8_t> popCat, Span<const uint8_t> popPayload,
                                  bool hasFourNode) noexcept {
    if (!hasFourNode) {
        return;
    }

    const UiVfxTimingSample s30 = RunSingleUiVfxTimingRun(popCat, popPayload, 30u, false, false);
    const UiVfxTimingSample s60 = RunSingleUiVfxTimingRun(popCat, popPayload, 60u, false, true);
    const UiVfxTimingSample s120 = RunSingleUiVfxTimingRun(popCat, popPayload, 120u, false, false);
    const UiVfxTimingSample s60Paused = RunSingleUiVfxTimingRun(popCat, popPayload, 60u, true, false);

    // All three refresh rates must produce identical UI particle state at both 0.5s and 1.0s.
    P23_E2E_CHECK(s60.midEffects == 1u && s60.midParticles > 0u && s60.midQuads > 0u);
    P23_E2E_CHECK(s60.endEffects == 1u && s60.endParticles > 0u && s60.endQuads > 0u);

    P23_E2E_CHECK(s30.midEffects == s60.midEffects && s120.midEffects == s60.midEffects);
    P23_E2E_CHECK(s30.midParticles == s60.midParticles && s120.midParticles == s60.midParticles);
    P23_E2E_CHECK(s30.midQuads == s60.midQuads && s120.midQuads == s60.midQuads);

    P23_E2E_CHECK(s30.endEffects == s60.endEffects && s120.endEffects == s60.endEffects);
    P23_E2E_CHECK(s30.endParticles == s60.endParticles && s120.endParticles == s60.endParticles);
    P23_E2E_CHECK(s30.endQuads == s60.endQuads && s120.endQuads == s60.endQuads);

    // World pause MUST NOT stop UI-clock effect, while WorldVisual advances remain 0.
    P23_E2E_CHECK(s60Paused.worldAdvances == 0u);
    P23_E2E_CHECK(s60Paused.uiAdvances == 60u);
    P23_E2E_CHECK(s60Paused.midParticles == s60.midParticles && s60Paused.midQuads == s60.midQuads);
    P23_E2E_CHECK(s60Paused.endParticles == s60.endParticles && s60Paused.endQuads == s60.endQuads);

    // 0-dt redraw MUST NOT advance UI-clock effect.
    P23_E2E_CHECK(s60.redrawStable);
}

// ----------------------------------------------------------------------------
// Wave 1 Regression D: TD-026 / P1-02 (Fail-Closed Dispatch & Real Material/Tween/UI Ops)
// ----------------------------------------------------------------------------
void RunTd026FailClosedDispatchTest() noexcept {
    using namespace nova::presentation::contract;

    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_td026", false).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    Array<uint8_t> emptyNpac = BuildEmptyNpac32(alloc);
    PresentationMountOptions emptyOpts{};
    emptyOpts.explicitEmptyCatalog = true;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, emptyNpac.AsSpan(), {}, emptyOpts).IsOk());

    // Step 1: spawn prefab + submit TweenSequence + real MaterialSetParam/ClearParam + UiBindImage/Unbind.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(501u))); // receipt #1, localRef 1

    ScriptPresentationCmd matSet{};
    matSet.opcode = ScriptUnifiedOpCode::PresMaterialSetParam;
    matSet.targetLocalRef = 1u;
    matSet.u32A = 7u;
    matSet.keyA = 7u;
    matSet.keyB = 1001u;
    matSet.u32B = 1u;
    matSet.f0 = 1.0f;
    matSet.f1 = 0.5f;
    matSet.f2 = 0.25f;
    matSet.f3 = 1.0f;
    P23_E2E_CHECK(host.PushCmd(matSet)); // receipt #2

    ScriptPresentationCmd matClear{};
    matClear.opcode = ScriptUnifiedOpCode::PresMaterialClearParam;
    matClear.targetLocalRef = 1u;
    matClear.u32A = 7u;
    matClear.keyA = 7u;
    matClear.keyB = 1001u;
    P23_E2E_CHECK(host.PushCmd(matClear)); // receipt #3

    ScriptPresentationCmd twSeq{};
    twSeq.opcode = ScriptUnifiedOpCode::PresTweenSequence;
    twSeq.targetLocalRef = 1u;
    twSeq.keyA = 10u;
    twSeq.keyB = 1u;
    twSeq.u32A = static_cast<uint32_t>(ClockDomain::VisualFrame);
    twSeq.f0 = 0.0f;
    twSeq.f1 = 100.0f;
    twSeq.f2 = 1.0f;
    P23_E2E_CHECK(host.PushCmd(twSeq)); // receipt #4, localRef 2

    ScriptPresentationCmd uiBind{};
    uiBind.opcode = ScriptUnifiedOpCode::PresUiBindImage;
    uiBind.keyA = 500u;
    uiBind.keyB = 600u;
    uiBind.targetLocalRef = 1u;
    uiBind.u32B = 1u;
    uiBind.assetGuid = kProjectSpriteTexGuid;
    P23_E2E_CHECK(host.PushCmd(uiBind)); // receipt #5

    ScriptPresentationCmd uiUnbind{};
    uiUnbind.opcode = ScriptUnifiedOpCode::PresUiUnbind;
    uiUnbind.keyA = 500u;
    uiUnbind.keyB = 600u;
    uiUnbind.u32B = 1u;
    P23_E2E_CHECK(host.PushCmd(uiUnbind)); // receipt #6

    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    // Advance one frame so TweenEngine resolves the submitted tween ticket into a live TweenHandle.
    host.ResetQueues();
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());

    // Step 2: verify receipts #1..#6 are Published/Ok, capture tween instanceId, and exercise
    //         PresTweenControl (pause/seek/stop) + unsupported ops (PresMaskPush, PresSpinePlayTrack)
    //         + missing clear/unbind lookups.
    host.ResetQueues();
    for (uint64_t r = 1u; r <= 6u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    for (uint32_t i = 0u; i < 6u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }
    P23_E2E_CHECK(host.queryResults[3].resultHandle.IsValid());
    const uint64_t tweenInstId = static_cast<uint64_t>(host.queryResults[3].resultHandle.slot);
    const uint32_t tweenPlayGen = host.queryResults[3].resultHandle.playGeneration;
    P23_E2E_CHECK(tweenInstId > 0u && tweenPlayGen > 0u);

    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(502u))); // receipt #7, localRef 1

    ScriptPresentationCmd twPause{};
    twPause.opcode = ScriptUnifiedOpCode::PresTweenControl;
    twPause.targetLocalRef = 1u;
    twPause.keyA = tweenInstId;
    twPause.u32A = tweenPlayGen;
    twPause.u32B = 0u; // SCRIPT_TWEEN_PAUSE
    twPause.f3 = 0.0f;
    P23_E2E_CHECK(host.PushCmd(twPause)); // receipt #8

    ScriptPresentationCmd twSeek = twPause;
    twSeek.u32B = 1u; // SCRIPT_TWEEN_SEEK
    twSeek.f3 = 0.25f;
    P23_E2E_CHECK(host.PushCmd(twSeek)); // receipt #9

    ScriptPresentationCmd twStop = twPause;
    twStop.u32B = 2u; // SCRIPT_TWEEN_STOP
    twStop.f3 = 0.0f;
    P23_E2E_CHECK(host.PushCmd(twStop)); // receipt #10

    // Unsupported presentation ops MUST fail closed with Failed + UnsupportedPlatform (NEVER Published/Ok).
    ScriptPresentationCmd maskPush{};
    maskPush.opcode = ScriptUnifiedOpCode::PresMaskPush;
    maskPush.u32A = 1u;
    maskPush.targetLocalRef = 1u;
    maskPush.f2 = 0.0f;
    P23_E2E_CHECK(host.PushCmd(maskPush)); // receipt #11

    ScriptPresentationCmd spinePlay{};
    spinePlay.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    spinePlay.targetLocalRef = 1u;
    spinePlay.u32A = 0u;
    spinePlay.keyB = 100u;
    spinePlay.f2 = 0.1f;
    spinePlay.flags = 1u;
    P23_E2E_CHECK(host.PushCmd(spinePlay)); // receipt #12

    // Negative checks: clearing already-cleared material param & unbinding already-unbound UI slot -> Failed/NotFound.
    P23_E2E_CHECK(host.PushCmd(matClear)); // receipt #13
    P23_E2E_CHECK(host.PushCmd(uiUnbind)); // receipt #14

    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    for (uint64_t r = 7u; r <= 14u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    // Receipts #7..#10: Prefab + Tween Pause/Seek/Stop -> Published/Ok.
    for (uint32_t i = 0u; i < 4u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }
    // Receipts #11..#12: PresMaskPush & PresSpinePlayTrack -> Failed/UnsupportedPlatform!
    for (uint32_t i = 4u; i < 6u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Failed);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::UnsupportedPlatform);
        P23_E2E_CHECK(!host.queryResults[i].resultHandle.IsValid());
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }
    // Receipts #13..#14: duplicate MaterialClearParam & UiUnbind -> Failed/NotFound!
    for (uint32_t i = 6u; i < 8u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Failed);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::NotFound);
        P23_E2E_CHECK(!host.queryResults[i].resultHandle.IsValid());
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }

    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device.Reset();
    emptyNpac.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
}

// ----------------------------------------------------------------------------
// Wave 1 Regression E: TD-027 / P1-03 (64-Slot Receipt Saturation Protection)
// ----------------------------------------------------------------------------
void RunTd027ReceiptSaturationTest() noexcept {
    using namespace nova::presentation::contract;

    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(devRes.IsOk() && static_cast<bool>(devRes.Value()));
    if (devRes.IsErr()) {
        return;
    }
    Unique<NullDevice> device = std::move(devRes.Value());

    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_td027", false).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    Array<uint8_t> emptyNpac = BuildEmptyNpac32(alloc);
    PresentationMountOptions emptyOpts{};
    emptyOpts.explicitEmptyCatalog = true;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, emptyNpac.AsSpan(), {}, emptyOpts).IsOk());

    // Accumulate 64 unacknowledged receipts across 8 steps (8 ops per step -> opOrdinals 1..8).
    for (uint32_t s = 0u; s < 8u; ++s) {
        host.ResetQueues();
        for (uint32_t k = 0u; k < 8u; ++k) {
            ScriptPresentationCmd qCmd{};
            qCmd.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
            qCmd.u32C = (s + k) % 3u;
            P23_E2E_CHECK(host.PushCmd(qCmd));
        }
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    }

    RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeReceipts == 64u);

    // Verify receipts #1, #32, #33, #64 are ALL queryable with intact status/opOrdinal, and snapshot enum is sorted.
    host.ResetQueues();
    host.captureActiveReceipts = true;
    P23_E2E_CHECK(host.PushQuery(1u));
    P23_E2E_CHECK(host.PushQuery(32u));
    P23_E2E_CHECK(host.PushQuery(33u));
    P23_E2E_CHECK(host.PushQuery(64u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    P23_E2E_CHECK(host.activeReceiptCount == 64u);
    P23_E2E_CHECK(host.activeReceipts[0].requestId == 1u);
    P23_E2E_CHECK(host.activeReceipts[31].requestId == 32u);
    P23_E2E_CHECK(host.activeReceipts[32].requestId == 33u);
    P23_E2E_CHECK(host.activeReceipts[63].requestId == 64u);
    const uint32_t expectedOrdinals[4] = {1u, 8u, 1u, 8u};
    for (uint32_t i = 0u; i < 4u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
        P23_E2E_CHECK(host.queryResults[i].opOrdinal == expectedOrdinals[i]);
    }

    // Submit a 65th command WITHOUT acknowledging any -> receipt #1 MUST NOT be overwritten!
    host.ResetQueues();
    ScriptPresentationCmd cmd65{};
    cmd65.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
    cmd65.u32C = 1u;
    P23_E2E_CHECK(host.PushCmd(cmd65));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeReceipts == 64u);

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(1u));
    P23_E2E_CHECK(host.PushQuery(32u));
    P23_E2E_CHECK(host.PushQuery(33u));
    P23_E2E_CHECK(host.PushQuery(64u));
    P23_E2E_CHECK(host.PushQuery(65u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    for (uint32_t i = 0u; i < 4u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryResults[i].opOrdinal == expectedOrdinals[i]);
    }
    P23_E2E_CHECK(!host.queryFound[4]); // 65th dropped on saturation; #1..#64 preserved intact!

    // Acknowledge receipt #1 -> duplicate ack fails -> submit 1 more command -> accepted into freed slot!
    host.ResetQueues();
    P23_E2E_CHECK(host.PushAck(1u));
    P23_E2E_CHECK(host.PushAck(1u)); // duplicate ack MUST fail!
    ScriptPresentationCmd cmdAfterFree{};
    cmdAfterFree.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
    cmdAfterFree.u32C = 2u;
    P23_E2E_CHECK(host.PushCmd(cmdAfterFree));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.ackOk[0]);
    P23_E2E_CHECK(!host.ackOk[1]);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeReceipts == 64u);

    // Inspect snapshot to discover the newly accepted receipt id (>= 65) and verify #1 is gone.
    host.ResetQueues();
    host.captureActiveReceipts = true;
    P23_E2E_CHECK(host.PushQuery(1u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(!host.queryFound[0]);
    P23_E2E_CHECK(host.activeReceiptCount == 64u);
    P23_E2E_CHECK(host.activeReceipts[0].requestId == 2u);
    const uint64_t acceptedNewId = host.activeReceipts[63].requestId;
    P23_E2E_CHECK(acceptedNewId >= 65u);

    // Query newly accepted receipt directly and confirm stale ack #1 still fails.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(acceptedNewId));
    P23_E2E_CHECK(host.PushAck(1u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0]);
    P23_E2E_CHECK(host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryResults[0].errorCode == ContractError::Ok);
    P23_E2E_CHECK(host.queryResults[0].opOrdinal == 1u);
    P23_E2E_CHECK(!host.ackOk[0]);

    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device.Reset();
    emptyNpac.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
}

// ----------------------------------------------------------------------------
// Wave 1 Regression F: TD-030 (Multi-Window Same view-key Isolation & Deferred Hit Publish)
// ----------------------------------------------------------------------------
void RunTd030MultiWindowAndDeferredHitTest() noexcept {
    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    Result<Unique<NullDevice>> dev1Res = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(dev1Res.IsOk() && static_cast<bool>(dev1Res.Value()));
    if (dev1Res.IsErr()) {
        return;
    }
    Unique<NullDevice> device1 = std::move(dev1Res.Value());

    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device1.Get(), &host, app, "p23_td030", true).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    // Create two distinct offscreen RenderTextures for char_win and shop_win.
    Result<uint32_t> rtChar = CreateRuntimeOffscreenTarget(app, 96u, 96u);
    Result<uint32_t> rtShop = CreateRuntimeOffscreenTarget(app, 64u, 64u);
    P23_E2E_CHECK(rtChar.IsOk() && rtChar.Value() >= 1u);
    P23_E2E_CHECK(rtShop.IsOk() && rtShop.Value() >= 1u);
    P23_E2E_CHECK(rtChar.IsOk() && rtShop.IsOk() && rtChar.Value() != rtShop.Value());

    // Mount two distinct windows ("char_win" & "shop_win"), BOTH using view-key="preview",
    // on document slots 1 and 2 via MountRuntimeUiPresentationDocumentForWindow.
    UiSlotMountDesc charSlot{};
    charSlot.viewKey = StringView("preview");
    charSlot.targetSlot = rtChar.IsOk() ? rtChar.Value() : 1u;
    charSlot.worldSpaceSource = true;
    charSlot.ownedByDocument = false;
    charSlot.interactive = true;
    charSlot.sourceWidth = 96.0f;
    charSlot.sourceHeight = 96.0f;

    UiSlotMountDesc shopSlot{};
    shopSlot.viewKey = StringView("preview");
    shopSlot.targetSlot = rtShop.IsOk() ? rtShop.Value() : 2u;
    shopSlot.worldSpaceSource = false;
    shopSlot.ownedByDocument = false;
    shopSlot.interactive = true;
    shopSlot.sourceWidth = 64.0f;
    shopSlot.sourceHeight = 64.0f;

    Result<uint32_t> charDocGen = MountRuntimeUiPresentationDocumentForWindow(
        app, 1u, StringView("char_win"), Span<const UiSlotMountDesc>(&charSlot, 1u));
    Result<uint32_t> shopDocGen = MountRuntimeUiPresentationDocumentForWindow(
        app, 2u, StringView("shop_win"), Span<const UiSlotMountDesc>(&shopSlot, 1u));
    P23_E2E_CHECK(charDocGen.IsOk() && charDocGen.Value() >= 1u);
    P23_E2E_CHECK(shopDocGen.IsOk() && shopDocGen.Value() >= 1u);

    P23_E2E_CHECK(app.PushUiWindow(StringView("char_win"), StringView(kCharWinPreviewRml), UiLayerMode::Overlay).IsOk());
    P23_E2E_CHECK(app.PushUiWindow(StringView("shop_win"), StringView(kShopWinPreviewRml), UiLayerMode::Overlay).IsOk());
    P23_E2E_CHECK(app.UiWindowStackDepth() == 2u);

    // Render a live frame -> BOTH windows must invoke <nova-view> callbacks without cross-window collision.
    (void)device1->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());

    RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiMountedDocuments == 2u);
    P23_E2E_CHECK(tel.uiNovaViewRenderCallbacks >= 2u);
    P23_E2E_CHECK(tel.uiSlotDrawsLastFrame == 2u);
    const uint32_t cbBeforeFault = tel.uiNovaViewRenderCallbacks;
    const uint64_t frameIdBeforeFault = app.PresentFrameId();

    // StageExtract succeeds, StageRender fails (injected RenderGraph fault) -> prepared hit snapshot
    // MUST be discarded and NOT advance published callbacks or PresentFrameId!
    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::InjectFeedbackLoopDecl);
    (void)device1->WaitIdle();
    Result<void> failedRender = app.RenderFrame();
    P23_E2E_CHECK(failedRender.IsErr());
    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
    app.ClearLastError();

    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiNovaViewRenderCallbacks == cbBeforeFault);
    P23_E2E_CHECK(app.PresentFrameId() == frameIdBeforeFault);

    // Device lost before render MUST ALSO prevent publishing hit snapshots, and RebindDevice recovers both windows!
    app.OnDeviceLost();
    P23_E2E_CHECK(app.IsDeviceLost());
    P23_E2E_CHECK(app.RenderFrame().IsErr());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiNovaViewRenderCallbacks == cbBeforeFault);
    P23_E2E_CHECK(app.PresentFrameId() == frameIdBeforeFault);

    Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, devDesc);
    P23_E2E_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
    Unique<NullDevice> device2 = std::move(dev2Res.Value());
    P23_E2E_CHECK(app.RebindDevice(device2.Get()).IsOk());
    P23_E2E_CHECK(!app.IsDeviceLost());

    (void)device2->WaitIdle();
    P23_E2E_CHECK(app.RenderFrame().IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiNovaViewRenderCallbacks == cbBeforeFault + 2u);
    P23_E2E_CHECK(tel.uiSlotDrawsLastFrame == 2u);
    P23_E2E_CHECK(app.PresentFrameId() == frameIdBeforeFault + 1u);

    // Close both documents and complete GPU retire fence -> leases return to 0.
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u, 10u).IsOk());
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 2u, 10u).IsOk());
    NotifyRuntimePresentationGpuFenceCompleted(app, 10u);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.uiMountedDocuments == 0u);
    P23_E2E_CHECK(tel.uiActiveLeases == 0u);

    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device2.Reset();
    device1.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
}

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
    // 8. Clean Zero-Leak Teardown (Baseline Suite)
    // ------------------------------------------------------------------------
    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device2.Reset();
    device.Reset();

    // ------------------------------------------------------------------------
    // 9. Wave 1 Behavioral Regressions (TD-024/026/027/028/029/030)
    // ------------------------------------------------------------------------
    RunTd024VfxPlanLeaseTest(popCat.AsSpan(), popPayload.AsSpan(), scriptHost.hasFourNodeEffect);
    RunTd028VfxIdentityAndReclamationTest(popCat.AsSpan(), popPayload.AsSpan(), scriptHost.hasFourNodeEffect);
    RunTd029UiParticleTimingTest(popCat.AsSpan(), popPayload.AsSpan(), scriptHost.hasFourNodeEffect);
    RunTd026FailClosedDispatchTest();
    RunTd027ReceiptSaturationTest();
    RunTd030MultiWindowAndDeferredHitTest();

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
