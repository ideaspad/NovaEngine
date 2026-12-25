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
#include "sequence/fixed_array.hpp"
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
constexpr uint64_t kSixtyHzEffectGuid = UINT64_C(0xAB00000000000002);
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
    if (!outPayload.Reserve(8u + 2u * 2u * 4u)) return false;
    // NRG1 is raw magic, uint16 width, uint16 height, then tightly packed RGBA8.
    (void)outPayload.TryPushBack('N');
    (void)outPayload.TryPushBack('R');
    (void)outPayload.TryPushBack('G');
    (void)outPayload.TryPushBack('1');
    WriteLe16(outPayload, 2u);
    WriteLe16(outPayload, 2u);
    for (uint32_t i = 0u; i < 4u; ++i) {
        (void)outPayload.TryPushBack(64u);
        (void)outPayload.TryPushBack(180u);
        (void)outPayload.TryPushBack(255u);
        (void)outPayload.TryPushBack(255u);
    }
    const LayoutDigest32 sha = ComputeSha256(outPayload.AsSpan());

    outCat = Array<uint8_t>(alloc);
    if (!outCat.Reserve(32u + 80u + 4u)) return false;
    WriteLe32(outCat, kNpacMagic);
    WriteLe16(outCat, kNpacMajorV1);
    WriteLe16(outCat, kNpacMinorV1);
    WriteLe32(outCat, 0u);
    WriteLe32(outCat, 1u); // recordCount
    WriteLe32(outCat, 0u); // edgeCount
    WriteLe32(outCat, 1u); // rootCount
    WriteLe64(outCat, 0u); // Two reserved uint32 fields.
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
    return outPayload.Size() == 24u && outCat.Size() == 32u + 80u + 4u;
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
    ScriptPresentationCmd stopB{};
    stopB.opcode = ScriptUnifiedOpCode::PresEffectStopEmission;
    stopB.keyA = instIdB;
    stopB.u32A = playGenB;
    stopB.flags = 1u;
    // Published handles are independent of this batch's local objects.
    P23_E2E_CHECK(host.PushCmd(stopB));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(3u));
    P23_E2E_CHECK(host.PushAck(3u));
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
    ScriptPresentationCmd releaseB{};
    releaseB.opcode = ScriptUnifiedOpCode::PresEffectRelease;
    releaseB.keyA = instIdB;
    releaseB.u32A = playGenB;
    P23_E2E_CHECK(host.PushCmd(releaseB));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(4u));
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
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
    P23_E2E_CHECK(tel.activeCpuVfxParticles > 0u);
    P23_E2E_CHECK(tel.extractedCpuVfxQuads > 0u);

    // Replay stale stop on released B (NotFound) and stale release on live A with wrong playGeneration (StaleLease).
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(stopB));                // receipt #5 -> NotFound
    ScriptPresentationCmd wrongGenA{};
    wrongGenA.opcode = ScriptUnifiedOpCode::PresEffectRelease;
    wrongGenA.keyA = instIdA;
    wrongGenA.u32A = playGenB; // wrong playGeneration for live A!
    P23_E2E_CHECK(host.PushCmd(wrongGenA));            // receipt #6 -> StaleLease
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(5u));
    P23_E2E_CHECK(host.PushQuery(6u));
    P23_E2E_CHECK(host.PushAck(5u));
    P23_E2E_CHECK(host.PushAck(6u));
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
    ScriptPresentationCmd releaseA{};
    releaseA.opcode = ScriptUnifiedOpCode::PresEffectRelease;
    releaseA.keyA = instIdA;
    releaseA.u32A = playGenA;
    P23_E2E_CHECK(host.PushCmd(releaseA));             // receipt #7
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(7u));
    P23_E2E_CHECK(host.PushAck(7u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeCpuVfxEffects == 0u);

    // 45 play & release cycles -> verify activeCpuVfx slots are reclaimed and never grow unboundedly.
    uint64_t nextReqId = 8u;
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

        const uint64_t relReqId = nextReqId++;
        host.ResetQueues();
        ScriptPresentationCmd relC{};
        relC.opcode = ScriptUnifiedOpCode::PresEffectRelease;
        relC.keyA = cInstId;
        relC.u32A = cPlayGen;
        P23_E2E_CHECK(host.PushCmd(relC));
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        host.ResetQueues();
        P23_E2E_CHECK(host.PushQuery(relReqId));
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
                                          uint32_t fps, bool pauseWorld, bool checkRedraw, uint64_t guid) noexcept {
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
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(guid, ClockDomain::UiUnscaled, 320.0f, 192.0f)));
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
            P23_E2E_CHECK(midTel.acceptedVfxLocalSteps == (guid == kFourNodeEffectGuid ? 60u : 30u));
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
    P23_E2E_CHECK(endTel.rejectedVfxAdvances == 0u && endTel.pendingVfxLocalSteps == 0u);
    printf("TD-029 hz=%u fps=%u pause=%d 0.5s=%u/%u/%u 1.0s=%u/%u/%u steps=%llu\n",
           guid == kFourNodeEffectGuid ? 120u : 60u, fps, pauseWorld ? 1 : 0,
           sample.midEffects, sample.midParticles, sample.midQuads, sample.endEffects, sample.endParticles,
           sample.endQuads, static_cast<unsigned long long>(endTel.acceptedVfxLocalSteps));

    if (checkRedraw) {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.RenderFrame().IsOk());
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.RenderFrame().IsOk());
        const RuntimePresentationTelemetry afterRedraw = QueryRuntimePresentationTelemetry(app);
        sample.redrawStable = (afterRedraw.redrawSkippedAdvances == endTel.redrawSkippedAdvances + 2u) &&
                              (afterRedraw.acceptedVfxLocalSteps == endTel.acceptedVfxLocalSteps) &&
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
                                  bool hasFourNode, uint64_t guid = kFourNodeEffectGuid) noexcept {
    if (!hasFourNode) {
        return;
    }

    const UiVfxTimingSample s30 = RunSingleUiVfxTimingRun(popCat, popPayload, 30u, false, false, guid);
    const UiVfxTimingSample s60 = RunSingleUiVfxTimingRun(popCat, popPayload, 60u, false, true, guid);
    const UiVfxTimingSample s120 = RunSingleUiVfxTimingRun(popCat, popPayload, 120u, false, false, guid);
    const UiVfxTimingSample s60Paused = RunSingleUiVfxTimingRun(popCat, popPayload, 60u, true, false, guid);

    // All three refresh rates must produce identical UI particle state at both 0.5s and 1.0s.
    P23_E2E_CHECK(s60.midEffects == 1u && s60.midParticles > 0u && s60.midQuads > 0u);
    // The original 120 Hz fixture drains before 1 s. The 60 Hz fixture has
    // a 1.5 s halo and keeps the live-at-1s regression coverage.
    if (guid == kFourNodeEffectGuid) {
        P23_E2E_CHECK(s60.endEffects == 0u && s60.endParticles == 0u && s60.endQuads == 0u);
    } else {
        P23_E2E_CHECK(s60.endEffects == 1u && s60.endParticles > 0u && s60.endQuads > 0u);
    }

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

enum class AnchorCase { Moving, FirstFrameDebt, Overload, DenseRefusal, LongDebt };

void RunAttachedVfxTest(Span<const uint8_t> cat, Span<const uint8_t> payload, AnchorCase mode) noexcept {
    using namespace nova::presentation::contract;
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = NullDevice::Create(alloc, desc);
    P23_E2E_CHECK(created.IsOk());
    if (!created) return;
    Unique<NullDevice> device = std::move(created.Value());
    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_anchor", false).IsOk());
    if (!app.IsInitialized()) return;
    PresentationMountOptions opts{};
    opts.explicitEmptyCatalog = false;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, cat, payload, opts).IsOk());
    auto spawn = MakePrefabCmd(201u);
    spawn.f2 = 2.0f;
    spawn.f3 = 4.0f;
    P23_E2E_CHECK(host.PushCmd(spawn));
    ScriptPresentationCmd move{};
    move.opcode = ScriptUnifiedOpCode::PresTweenSequence;
    move.targetLocalRef = 1u;
    move.keyA = 10u;
    move.keyB = 1u;
    move.u32A = static_cast<uint32_t>(ClockDomain::VisualFrame);
    move.f0 = 64.0f;
    move.f1 = 184.0f;
    move.f2 = mode == AnchorCase::LongDebt ? 30.0f : 1.0f;
    P23_E2E_CHECK(host.PushCmd(move));
    auto play = MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 3.0f, 2.0f);
    play.targetLocalRef = 1u;
    P23_E2E_CHECK(host.PushCmd(play));
    auto bad = play;
    bad.targetLocalRef = 3u; // A play, not an entity.
    P23_E2E_CHECK(host.PushCmd(bad));
    bad.targetLocalRef = 0u;
    bad.keyA = 77u; // No host for this bone.
    P23_E2E_CHECK(host.PushCmd(bad));
    bad = play;
    bad.u32B = 2u; // A single count cannot replace four schedules.
    P23_E2E_CHECK(host.PushCmd(bad));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    for (uint32_t id = 1u; id <= 6u; ++id) {
        P23_E2E_CHECK(host.PushQuery(id) && host.PushAck(id));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    for (uint32_t i = 0; i < 6u; ++i) {
        const auto& receipt = host.queryResults[i];
        P23_E2E_CHECK(host.queryFound[i] && receipt.IsConsistent());
        P23_E2E_CHECK(receipt.status == (i < 3u ? ReceiptStatus::Published : ReceiptStatus::Failed));
        if (i >= 3u) P23_E2E_CHECK(!receipt.resultHandle.IsValid() && receipt.errorCode != ContractError::Ok);
    }
    const auto handle = host.queryResults[2].resultHandle;
    P23_E2E_CHECK(!QueryRuntimeVfxAnchor(app, host.queryResults[0].resultHandle));
    auto stale = handle;
    ++stale.playGeneration;
    P23_E2E_CHECK(!QueryRuntimeVfxAnchor(app, stale));
    stale = handle;
    ++stale.world.raw;
    P23_E2E_CHECK(!QueryRuntimeVfxAnchor(app, stale));
    stale = handle;
    ++stale.session;
    P23_E2E_CHECK(!QueryRuntimeVfxAnchor(app, stale));
    host.ResetQueues();
    const auto checkAnchor = [&](float expectedX, uint64_t expectedRejections = 0u) noexcept {
        const auto a = QueryRuntimeVfxAnchor(app, handle);
        const auto tel = QueryRuntimePresentationTelemetry(app);
        printf("P23 attachment x=%.3f y=%.3f steps=%llu pending=%llu rejected=%llu\n",
               a ? a.Value().x : -1.0f, a ? a.Value().y : -1.0f,
               static_cast<unsigned long long>(tel.acceptedVfxLocalSteps),
               static_cast<unsigned long long>(tel.pendingVfxLocalSteps),
               static_cast<unsigned long long>(tel.rejectedVfxAdvances));
        P23_E2E_CHECK(a && a.Value().x > expectedX - 0.01f && a.Value().x < expectedX + 0.01f);
        P23_E2E_CHECK(a && a.Value().y == 72.0f);
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u && tel.rejectedVfxAdvances == expectedRejections);
    };
    if (mode == AnchorCase::LongDebt) {
        // Drive an attached long-lived effect past the 128 exact-segment limit.
        // Reconstruct the account from admitted deltas, never crediting rejected input.
        uint64_t rejected = 0u;
        uint64_t pending = 0u;
        uint64_t successful = 0u;
        // A separate, unbounded-for-this-test record of every admitted sample.
        // The tween follows wall time. The particle clock excludes rejected deltas.
        struct Snapshot { uint64_t atStep; double x; };
        FixedArray<Snapshot, 1025u> history{};
        history[0] = {0u, 70.0};
        size_t last = 0u;
        size_t left = 0u;
        uint64_t visualTime = 0u;
        bool recovered = false;
        for (unsigned i = 1u; i <= 1024u; ++i) {
            const bool fast = i > 201u;
            const uint64_t interval = fast ? 2u : 12u;
            if (i != 1u) visualTime += interval;
            (void)device->WaitIdle();
            P23_E2E_CHECK(app.AdvanceFrame(fast ? 1.0 / 60.0 : 0.1).IsOk());
            const auto tel = QueryRuntimePresentationTelemetry(app);
            const bool blocked = tel.rejectedVfxAdvances != rejected;
            if (blocked) {
                ++rejected;
                P23_E2E_CHECK(tel.lastVfxAdvanceError == ErrorCode::OutOfCapacity);
            } else {
                pending += interval;
                // 120 px over 30 s at 120 Hz. One frame may bridge rejected samples.
                const double x = 70.0 + static_cast<double>(visualTime > 3600u ? 3600u : visualTime) / 30.0;
                history[last + 1u] = {history[last].atStep + interval, x};
                ++last;
            }
            const auto steps = pending > 4u ? 4u : pending;
            successful += steps;
            pending -= steps;
            if ((blocked && !recovered) || i == 97u || i == 201u || i == 1024u) {
                printf("P23 exact frame=%u steps=%llu pending=%llu rejected=%llu backlogOnly=%llu\n",
                       i, static_cast<unsigned long long>(tel.acceptedVfxLocalSteps),
                       static_cast<unsigned long long>(tel.pendingVfxLocalSteps),
                       static_cast<unsigned long long>(tel.rejectedVfxAdvances),
                       static_cast<unsigned long long>(tel.backlogOnlyVfxLocalSteps));
            }
            P23_E2E_CHECK(tel.rejectedVfxAdvances == rejected);
            P23_E2E_CHECK(tel.acceptedVfxLocalSteps == successful);
            P23_E2E_CHECK(tel.backlogOnlyVfxLocalSteps == 4u * rejected);
            P23_E2E_CHECK(tel.pendingVfxLocalSteps == pending);
            P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
            if (i == 97u) P23_E2E_CHECK(rejected == 0u);
            if (i == 201u) P23_E2E_CHECK(rejected > 0u);
            const auto anchor = QueryRuntimeVfxAnchor(app, handle);
            P23_E2E_CHECK(anchor.IsOk() && anchor.Value().y == 72.0f);
            while (left < last && history[left + 1u].atStep <= successful) ++left;
            double predicted = history[left].x;
            if (left != last) {
                const Snapshot& right = history[left + 1u];
                const double t = static_cast<double>(successful - history[left].atStep) /
                                 static_cast<double>(right.atStep - history[left].atStep);
                predicted += (right.x - predicted) * t;
            }
            // Production rounds each visual delta to nanoseconds. Even over all
            // 1024 deltas the resulting position difference is under 0.01 px.
            P23_E2E_CHECK(anchor && anchor.Value().x > predicted - 0.01 && anchor.Value().x < predicted + 0.01);
            if (blocked && !recovered) {
                const float expected = 70.0f + 4.0f * (static_cast<float>(successful) / 120.0f - 0.1f);
                checkAnchor(expected, rejected);
                (void)device->WaitIdle();
                P23_E2E_CHECK(app.RenderFrame().IsOk());
                const auto before = QueryRuntimePresentationTelemetry(app);
                P23_E2E_CHECK(before.acceptedVfxLocalSteps == successful && before.pendingVfxLocalSteps == pending);
                (void)device->WaitIdle();
                auto next = NullDevice::Create(alloc, desc);
                P23_E2E_CHECK(next.IsOk());
                if (!next) return;
                app.OnDeviceLost();
                device = std::move(next.Value());
                P23_E2E_CHECK(app.RebindDevice(device.Get()).IsOk());
                P23_E2E_CHECK(app.AdvanceFrame(0.1).IsOk());
                const auto after = QueryRuntimePresentationTelemetry(app);
                P23_E2E_CHECK(after.acceptedVfxLocalSteps == successful && after.pendingVfxLocalSteps == pending);
                P23_E2E_CHECK(after.backlogOnlyVfxLocalSteps == rejected * 4u);
                checkAnchor(expected, rejected);
                recovered = true;
            }
        }
        P23_E2E_CHECK(recovered && rejected > 0u && pending == 0u);
        (void)device->WaitIdle();
        app.Shutdown();
        device.Reset();
        P23_E2E_CHECK(!app.HasRetainedMemory() && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
        return;
    }

    if (mode == AnchorCase::Overload || mode == AnchorCase::DenseRefusal) {
        // Both cases remain below one 120 Hz step. Preserve the original 64/80
        // regression and explicitly fill the 128-segment queue in the second case.
        const bool dense = mode == AnchorCase::DenseRefusal;
        const double dt = dense ? 0.00005 : 0.0001;
        const uint64_t rejected = dense ? 1u : 0u;
        const auto tick = [&](double seconds) noexcept {
            (void)device->WaitIdle();
            P23_E2E_CHECK(app.AdvanceFrame(seconds).IsOk());
        };
        for (unsigned i = 0u; i < (dense ? 128u : 64u); ++i) tick(dt);
        const auto full = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(full.acceptedVfxLocalSteps == 0u && full.rejectedVfxAdvances == 0u);
        P23_E2E_CHECK(full.backlogOnlyVfxLocalSteps == 0u);
        for (unsigned i = 0u; i < (dense ? 1u : 16u); ++i) tick(dt);
        const auto observed = QueryRuntimePresentationTelemetry(app);
        printf("P23 anchor overload steps=%llu rejected=%llu\n", static_cast<unsigned long long>(observed.acceptedVfxLocalSteps),
               static_cast<unsigned long long>(observed.rejectedVfxAdvances));
        P23_E2E_CHECK(observed.acceptedVfxLocalSteps == 0u && observed.rejectedVfxAdvances == rejected);
        P23_E2E_CHECK(observed.backlogOnlyVfxLocalSteps == 0u);
        (void)device->WaitIdle();
        if (dense) {
            P23_E2E_CHECK(observed.lastVfxAdvanceError == ErrorCode::OutOfCapacity);
            P23_E2E_CHECK(app.RenderFrame().IsOk());
            checkAnchor(70.0f, rejected);
            (void)device->WaitIdle();
        }
        auto next = NullDevice::Create(alloc, desc);
        P23_E2E_CHECK(next.IsOk());
        if (!next) return;
        app.OnDeviceLost();
        device = std::move(next.Value());
        P23_E2E_CHECK(app.RebindDevice(device.Get()).IsOk());
        tick(0.001); // first frame resets the baseline
        const auto resumed = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(resumed.acceptedVfxLocalSteps == 0u && resumed.rejectedVfxAdvances == rejected);
        P23_E2E_CHECK(resumed.backlogOnlyVfxLocalSteps == 0u);
        // An input crossing the next step resumes the exact path. The first
        // tween update publishes its initial phase. In the dense case the host
        // also moved one extra tick while the VFX clock rejected that input.
        tick(dense ? 0.002 : 0.001);
        const float initialPhaseOffset = dense ? 0.0f : 120.0f * 0.0001f;
        checkAnchor(71.0f - initialPhaseOffset, rejected);
        const auto advanced = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(advanced.acceptedVfxLocalSteps == 1u && advanced.pendingVfxLocalSteps == 0u);
        P23_E2E_CHECK(advanced.backlogOnlyVfxLocalSteps == 0u);
        tick(1.0 / 120.0);
        checkAnchor(72.0f - initialPhaseOffset, rejected);
        (void)device->WaitIdle();
        app.Shutdown();
        device.Reset();
        P23_E2E_CHECK(!app.HasRetainedMemory() && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
        return;
    }
    const auto verify = [&](float x, uint64_t steps, uint64_t pending) noexcept {
        checkAnchor(x);
        const auto counters = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(counters.acceptedVfxLocalSteps == steps && counters.pendingVfxLocalSteps == pending);
        P23_E2E_CHECK(counters.backlogOnlyVfxLocalSteps == 0u);
        (void)device->WaitIdle();
    };
    verify(70, 0u, 0u);
    // The first visual update publishes the initial tween phase even when
    // the particle clock is already accumulating time (P05, tween section 4).
    const bool moving = mode == AnchorCase::Moving;
    if (moving) {
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        verify(70, 2u, 0u);
    }
    P23_E2E_CHECK(app.AdvanceFrame(0.1).IsOk()); // 12 due, four accepted.
    verify(moving ? 74.0f : 70.0f, moving ? 6u : 4u, 8u);
    P23_E2E_CHECK(app.RenderFrame().IsOk());
    verify(moving ? 74.0f : 70.0f, moving ? 6u : 4u, 8u);
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 120.0).IsOk());
    verify(moving ? 78.0f : 70.0f, moving ? 10u : 8u, 5u);
    if (!moving) {
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        verify(70, 12u, 3u);
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
        verify(74, 16u, 1u);
    }
    P23_E2E_CHECK(app.Restart().IsOk());
    P23_E2E_CHECK(!QueryRuntimeVfxAnchor(app, handle));
    app.Shutdown();
    device.Reset();
    P23_E2E_CHECK(!app.HasRetainedMemory() && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

// The live CPU particle pools survive device replacement. Exercise a stop before
// the first delayed burst and a second recovery beyond the old 64-sample log.
void RunTd024RetainedCpuVfxTest(Span<const uint8_t> cat, Span<const uint8_t> payload) noexcept {
    using namespace nova::presentation::contract;
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = NullDevice::Create(alloc, desc);
    P23_E2E_CHECK(created.IsOk());
    if (!created) return;
    Unique<NullDevice> device = std::move(created.Value());
    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_keep", false).IsOk());
    if (!app.IsInitialized()) return;
    PresentationMountOptions opts{};
    opts.explicitEmptyCatalog = false;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, cat, payload, opts).IsOk());
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 80, 100)));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(1u) && host.PushAck(1u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
    const auto handle = host.queryResults[0].resultHandle;
    host.ResetQueues();
    const auto advance = [&](unsigned n) noexcept {
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(static_cast<double>(n) / 120.0).IsOk());
    };
    advance(1u);
    ScriptPresentationCmd stop{};
    stop.opcode = ScriptUnifiedOpCode::PresEffectStopEmission;
    stop.keyA = handle.slot;
    stop.u32A = handle.playGeneration;
    stop.flags = 1u;
    P23_E2E_CHECK(host.PushCmd(stop));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    P23_E2E_CHECK(host.PushQuery(2u) && host.PushAck(2u));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
    host.ResetQueues();
    const auto recover = [&](uint64_t step) noexcept -> bool {
        (void)device->WaitIdle();
        const auto before = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(before.acceptedVfxLocalSteps == step && before.activeCpuVfxEffects == 1u);
        auto next = NullDevice::Create(alloc, desc);
        P23_E2E_CHECK(next.IsOk());
        if (!next) return false;
        app.OnDeviceLost();
        P23_E2E_CHECK(app.IsDeviceLost());
        device = std::move(next.Value());
        P23_E2E_CHECK(app.RebindDevice(nullptr).Code() == ErrorCode::InvalidArgument);
        app.ClearLastError();
        const auto result = app.RebindDevice(device.Get());
        printf("TD-024 CPU retained step=%llu particles=%llu rebind=%u\n", static_cast<unsigned long long>(step),
               static_cast<unsigned long long>(before.activeCpuVfxParticles), static_cast<unsigned>(result.Code()));
        P23_E2E_CHECK(result.IsOk() && !app.IsDeviceLost());
        if (!result) return false;
        P23_E2E_CHECK(app.RenderFrame().IsOk());
        advance(1u); // C05-01 first real-time frame resets the baseline.
        const auto after = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(after.acceptedVfxLocalSteps == step && after.activeCpuVfxEffects == 1u);
        P23_E2E_CHECK(after.activeCpuVfxParticles == before.activeCpuVfxParticles);
        P23_E2E_CHECK(after.extractedCpuVfxQuads == before.extractedCpuVfxQuads);
        P23_E2E_CHECK(after.extractedCpuVfxTrails == before.extractedCpuVfxTrails);
        return true;
    };
    if (!recover(1u)) return;
    advance(1u);
    const auto stopped = QueryRuntimePresentationTelemetry(app);
    printf("TD-024 after stop step=%llu particles=%llu\n", static_cast<unsigned long long>(stopped.acceptedVfxLocalSteps),
           static_cast<unsigned long long>(stopped.activeCpuVfxParticles));
    P23_E2E_CHECK(stopped.acceptedVfxLocalSteps == 2u && stopped.activeCpuVfxParticles == 2u);
    for (unsigned i = 0u; i < 16u; ++i) advance(4u);
    if (!recover(66u)) return;
    advance(1u);
    const auto resumed = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(resumed.acceptedVfxLocalSteps == 67u && resumed.activeCpuVfxParticles == 1u);
    (void)device->WaitIdle();
    app.Shutdown();
}


void RunTd029MixedStepTest(Span<const uint8_t> cat, Span<const uint8_t> payload) noexcept {
    using namespace nova::presentation::contract;
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto created = NullDevice::Create(alloc, desc);
    P23_E2E_CHECK(created.IsOk());
    if (created.IsErr()) return;
    Unique<NullDevice> device = std::move(created.Value());
    FlexPresentationScriptHost host{};
    Runtime2DApp app{};
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_mixed", false).IsOk());
    if (!app.IsInitialized()) return;
    PresentationMountOptions opts{};
    opts.explicitEmptyCatalog = false;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, cat, payload, opts).IsOk());
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 80, 100)));
    P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kSixtyHzEffectGuid, ClockDomain::VisualFrame, 160, 100)));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    const auto frame = [&](double dt, uint64_t accepted, uint64_t pending) noexcept {
        (void)device->WaitIdle();
        P23_E2E_CHECK((dt == 0 ? app.RenderFrame() : app.AdvanceFrame(dt)).IsOk());
        const auto tel = QueryRuntimePresentationTelemetry(app);
        printf("TD-029 mixed dt=%.6f steps=%llu pending=%llu\n", dt,
               static_cast<unsigned long long>(tel.acceptedVfxLocalSteps),
               static_cast<unsigned long long>(tel.pendingVfxLocalSteps));
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 2u && tel.rejectedVfxAdvances == 0u);
        P23_E2E_CHECK(tel.acceptedVfxLocalSteps == accepted && tel.pendingVfxLocalSteps == pending);
    };
    frame(1.0 / 120.0, 1, 0);
    frame(1.0 / 120.0, 3, 0);
    frame(0.1, 11, 10); // 12 + 6 due. Each play consumes 4 and carries the rest.
    frame(0.0, 11, 10);
    app.SetPaused(true);
    frame(1.0 / 60.0, 11, 10);
    app.SetPaused(false);
    frame(1.0 / 60.0, 11, 10); // Kernel resets its visual baseline on the first resumed frame.
    frame(1.0 / 60.0, 18, 6);
    frame(1.0 / 60.0, 23, 4);
    frame(1.0 / 60.0, 28, 2);
    frame(1.0 / 60.0, 33, 0);
    app.Shutdown();
    device.Reset();
    P23_E2E_CHECK(!app.HasRetainedMemory() && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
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
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "p23_td026", true).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    Array<uint8_t> emptyNpac = BuildEmptyNpac32(alloc);
    PresentationMountOptions emptyOpts{};
    emptyOpts.explicitEmptyCatalog = true;
    P23_E2E_CHECK(MountRuntimePresentationCatalog(app, emptyNpac.AsSpan(), {}, emptyOpts).IsOk());

    uint8_t texPixels[4u * 4u * 4u]{};
    for (auto& channel : texPixels) channel = 255u;
    P23_E2E_CHECK(app.RegisterProjectTextureRGBA8(kProjectSpriteTexGuid, 4u, 4u,
                                                  Span<const uint8_t>(texPixels, sizeof(texPixels)), false)
                      .IsOk());

    UiSlotMountDesc imageSlot{};
    imageSlot.viewKey = StringView("preview");
    imageSlot.sourceInstanceId = UINT64_C(0x100000002);
    imageSlot.ownedByDocument = true;
    const StringView windowId("char_win");
    constexpr uint64_t slotKey = UINT64_C(0x100000258);
    P23_E2E_CHECK(MountRuntimeUiImageSlot(app, 1u, windowId, slotKey, imageSlot).Code() == ErrorCode::NotFound);
    P23_E2E_CHECK(app.PushUiWindow(windowId, StringView(kCharWinPreviewRml), UiLayerMode::Overlay).IsOk());
    imageSlot.viewKey = StringView("missing");
    P23_E2E_CHECK(MountRuntimeUiImageSlot(app, 1u, windowId, slotKey, imageSlot).Code() == ErrorCode::NotFound);
    imageSlot.viewKey = StringView("preview");
    const auto mounted = MountRuntimeUiImageSlot(app, 1u, windowId, slotKey, imageSlot);
    P23_E2E_CHECK(mounted.IsOk());
    if (mounted.IsErr()) return;
    const auto lease = mounted.Value();

    // Step 1: spawn prefab + submit TweenSequence + real MaterialSetParam/ClearParam + UiBindImage/Unbind.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(501u))); // receipt #1, localRef 1

    ScriptPresentationCmd sprite{};
    sprite.opcode = ScriptUnifiedOpCode::PresSpriteBind;
    sprite.targetLocalRef = 1u;
    sprite.keyA = 7u;
    sprite.assetGuid = kProjectSpriteTexGuid;
    P23_E2E_CHECK(host.PushCmd(sprite)); // receipt #2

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
    P23_E2E_CHECK(host.PushCmd(matSet)); // receipt #3

    ScriptPresentationCmd matClear{};
    matClear.opcode = ScriptUnifiedOpCode::PresMaterialClearParam;
    matClear.targetLocalRef = 1u;
    matClear.u32A = 7u;
    matClear.keyA = 7u;
    matClear.keyB = 1001u;
    P23_E2E_CHECK(host.PushCmd(matClear)); // receipt #4

    ScriptPresentationCmd twSeq{};
    twSeq.opcode = ScriptUnifiedOpCode::PresTweenSequence;
    twSeq.targetLocalRef = 1u;
    twSeq.keyA = 10u;
    twSeq.keyB = 1u;
    twSeq.u32A = static_cast<uint32_t>(ClockDomain::VisualFrame);
    twSeq.f0 = 0.0f;
    twSeq.f1 = 100.0f;
    twSeq.f2 = 1.0f;
    P23_E2E_CHECK(host.PushCmd(twSeq)); // receipt #5, localRef 2

    ScriptPresentationCmd uiBind{};
    uiBind.opcode = ScriptUnifiedOpCode::PresUiBindImage;
    uiBind.keyA = lease.windowLeaseId;
    uiBind.keyB = lease.slotKey;
    uiBind.targetLocalRef = 1u;
    uiBind.u32B = lease.bindingGeneration;
    uiBind.assetGuid = kProjectSpriteTexGuid;
    // Addressing is exclusive. Declarative requests resolve after the window transaction,
    // explicit requests require the actual document and binding generation.
    {
        ScriptPresentationCmd address = uiBind;
        P23_E2E_CHECK(!ValidatePresentationCommand(address, 1u, 1u).HasError());
        address.flags = 1u;
        address.u32B = 0u;
        P23_E2E_CHECK(ValidatePresentationCommand(address, 1u, 1u).HasError());
        address.opcode = ScriptUnifiedOpCode::PresUiBindVisual;
        P23_E2E_CHECK(!ValidatePresentationCommand(address, 1u, 1u).HasError());
        P23_E2E_CHECK(ValidatePresentationCommand(address, 1u, 0u).HasError());
        address.u32B = 1u;
        P23_E2E_CHECK(ValidatePresentationCommand(address, 1u, 1u).HasError());
        address.flags = 2u;
        P23_E2E_CHECK(ValidatePresentationCommand(address, 1u, 1u).HasError());
        address.opcode = ScriptUnifiedOpCode::PresUiUnbind;
        address.flags = 1u;
        address.u32B = 0u;
        address.targetLocalRef = 0u;
        P23_E2E_CHECK(!ValidatePresentationCommand(address, 1u, 0u).HasError());
        address.flags = 0u;
        P23_E2E_CHECK(ValidatePresentationCommand(address, 1u, 0u).HasError());
    }

    P23_E2E_CHECK(host.PushCmd(uiBind)); // receipt #6

    ScriptPresentationCmd uiUnbind{};
    uiUnbind.opcode = ScriptUnifiedOpCode::PresUiUnbind;
    uiUnbind.keyA = lease.windowLeaseId;
    uiUnbind.keyB = lease.slotKey;
    uiUnbind.u32B = lease.bindingGeneration;
    P23_E2E_CHECK(host.PushCmd(uiUnbind)); // receipt #7

    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    // Advance one frame so TweenEngine resolves the submitted tween ticket into a live TweenHandle.
    host.ResetQueues();
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());

    // Step 2: verify receipts #1..#7 are Published/Ok, capture tween instanceId, and exercise
    //         PresTweenControl (pause/seek/stop) + unsupported ops (PresMaskPush, PresSpinePlayTrack)
    //         + missing clear/unbind lookups.
    host.ResetQueues();
    for (uint64_t r = 1u; r <= 7u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    for (uint32_t i = 0u; i < 7u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }
    P23_E2E_CHECK(host.queryResults[4].resultHandle.IsValid());
    const uint64_t tweenInstId = static_cast<uint64_t>(host.queryResults[4].resultHandle.slot);
    const uint32_t tweenPlayGen = host.queryResults[4].resultHandle.playGeneration;
    P23_E2E_CHECK(tweenInstId > 0u && tweenPlayGen > 0u);

    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(502u))); // receipt #8, localRef 1

    ScriptPresentationCmd twPause{};
    twPause.opcode = ScriptUnifiedOpCode::PresTweenControl;
    twPause.targetLocalRef = 0u; // Address the published tween slot, not a batch-local entity.
    twPause.keyA = tweenInstId;
    twPause.u32A = tweenPlayGen;
    twPause.u32B = 0u; // SCRIPT_TWEEN_PAUSE
    twPause.f3 = 0.0f;
    P23_E2E_CHECK(host.PushCmd(twPause)); // receipt #9

    ScriptPresentationCmd twSeek = twPause;
    twSeek.u32B = 1u; // SCRIPT_TWEEN_SEEK
    twSeek.f3 = 0.25f;
    P23_E2E_CHECK(host.PushCmd(twSeek)); // receipt #10

    ScriptPresentationCmd twStop = twPause;
    twStop.u32B = 2u; // SCRIPT_TWEEN_STOP
    twStop.f3 = 0.0f;
    P23_E2E_CHECK(host.PushCmd(twStop)); // receipt #11

    // Unsupported presentation ops MUST fail closed with Failed + UnsupportedPlatform (NEVER Published/Ok).
    ScriptPresentationCmd maskPush{};
    maskPush.opcode = ScriptUnifiedOpCode::PresMaskPush;
    maskPush.u32A = 1u;
    maskPush.targetLocalRef = 1u;
    maskPush.f2 = 0.0f;
    P23_E2E_CHECK(host.PushCmd(maskPush)); // receipt #12

    ScriptPresentationCmd spinePlay{};
    spinePlay.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    spinePlay.targetLocalRef = 1u;
    spinePlay.u32A = 0u;
    spinePlay.keyB = 100u;
    spinePlay.f2 = 0.1f;
    spinePlay.flags = 1u;
    P23_E2E_CHECK(host.PushCmd(spinePlay)); // receipt #13

    // Negative checks: clearing already-cleared material param & unbinding already-unbound UI slot -> Failed/NotFound.
    P23_E2E_CHECK(host.PushCmd(matClear)); // receipt #14
    P23_E2E_CHECK(host.PushCmd(uiUnbind)); // receipt #15

    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

    host.ResetQueues();
    for (uint64_t r = 8u; r <= 15u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    // Receipts #8..#11: Prefab + Tween Pause/Seek/Stop -> Published/Ok.
    for (uint32_t i = 0u; i < 4u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }
    // Receipts #12..#13: PresMaskPush & PresSpinePlayTrack -> Failed/UnsupportedPlatform!
    for (uint32_t i = 4u; i < 6u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Failed);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::UnsupportedPlatform);
        P23_E2E_CHECK(!host.queryResults[i].resultHandle.IsValid());
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }
    // Receipts #14..#15: duplicate MaterialClearParam & UiUnbind -> Failed/NotFound!
    for (uint32_t i = 6u; i < 8u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Failed);
        P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::NotFound);
        P23_E2E_CHECK(!host.queryResults[i].resultHandle.IsValid());
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
    }

    // Same local reference and component key in a later batch, different entity.
    // Retry a rejected out-of-range value, then rebind without losing the tint.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(503u)));
    P23_E2E_CHECK(host.PushCmd(sprite));
    matSet.keyA = 0u; // The script bridge supplies only u32A for the slot.
    ScriptPresentationCmd invalidTint = matSet;
    invalidTint.f3 = 2.0f;
    P23_E2E_CHECK(host.PushCmd(invalidTint));
    P23_E2E_CHECK(host.PushCmd(matSet));
    P23_E2E_CHECK(host.PushCmd(sprite));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    for (uint64_t r = 16u; r <= 20u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    for (uint32_t i = 0u; i < 5u; ++i) {
        P23_E2E_CHECK(host.queryFound[i]);
        P23_E2E_CHECK(host.queryResults[i].IsConsistent());
        P23_E2E_CHECK(host.queryResults[i].status == (i == 2u ? ReceiptStatus::Failed : ReceiptStatus::Published));
        P23_E2E_CHECK(host.queryResults[i].errorCode == (i == 2u ? ContractError::InvalidArgument : ContractError::Ok));
    }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    nova::runtime2d::PresentationSpriteSnapshot snapshot{};
    P23_E2E_CHECK(app.InspectPresentationSprite(1u, 501u, 7u, snapshot));
    P23_E2E_CHECK(snapshot.colorRgba == UINT32_C(0xffffffff));
    P23_E2E_CHECK(app.InspectPresentationSprite(1u, 503u, 7u, snapshot));
    P23_E2E_CHECK(snapshot.colorRgba == UINT32_C(0xff4080ff));
#endif

    // The script bridge only supplies a batch-local entity. Force a real
    // render between bind and unbind, then inspect the sampled texture.
    uiBind.assetGuid = 0u;
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(504u))); // #21
    P23_E2E_CHECK(host.PushCmd(sprite));             // #22
    P23_E2E_CHECK(host.PushCmd(uiBind));             // #23
    ScriptPresentationCmd missing = uiBind;
    missing.keyA = 500u;
    missing.keyB = 600u;
    P23_E2E_CHECK(host.PushCmd(missing));            // #24, unmounted
    ScriptPresentationCmd stale = uiUnbind;
    ++stale.u32B;
    P23_E2E_CHECK(host.PushCmd(stale));              // #25, wrong table generation
    ScriptPresentationCmd wrongSlot = uiUnbind;
    wrongSlot.keyB = static_cast<uint32_t>(lease.slotKey);
    P23_E2E_CHECK(host.PushCmd(wrongSlot));          // #26, matching low bits only
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    P23_E2E_CHECK(RuntimeUiImageWasDrawn(app, lease, kProjectSpriteTexGuid));
    P23_E2E_CHECK(QueryRuntimePresentationTelemetry(app).uiSlotDrawsLastFrame == 1u);

    host.ResetQueues();
    for (uint64_t r = 21u; r <= 26u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(host.PushCmd(uiUnbind));            // #27
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    for (uint32_t i = 0u; i < 6u; ++i) {
        P23_E2E_CHECK(host.queryFound[i] && host.queryResults[i].IsConsistent());
        P23_E2E_CHECK(host.queryResults[i].status == (i < 3u ? ReceiptStatus::Published : ReceiptStatus::Failed));
        const auto error = i < 3u ? ContractError::Ok : (i == 4u ? ContractError::StaleLease : ContractError::NotFound);
        P23_E2E_CHECK(host.queryResults[i].errorCode == error);
    }
    host.ResetQueues();
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    P23_E2E_CHECK(!RuntimeUiImageWasDrawn(app, lease, kProjectSpriteTexGuid));
    P23_E2E_CHECK(QueryRuntimePresentationTelemetry(app).uiSlotDrawsLastFrame == 0u);
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u).IsOk());
    const auto remounted = MountRuntimeUiImageSlot(app, 1u, windowId, slotKey, imageSlot);
    P23_E2E_CHECK(remounted.IsOk() && remounted.Value().windowLeaseId != lease.windowLeaseId);
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(uiUnbind));            // #28, old document lease
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    host.ResetQueues();
    for (uint64_t r = 27u; r <= 28u; ++r) {
        P23_E2E_CHECK(host.PushQuery(r));
        P23_E2E_CHECK(host.PushAck(r));
    }
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(host.queryFound[0] && host.queryResults[0].status == ReceiptStatus::Published);
    P23_E2E_CHECK(host.queryFound[1] && host.queryResults[1].status == ReceiptStatus::Failed);
    P23_E2E_CHECK(host.queryResults[1].errorCode == ContractError::StaleLease);
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u).IsOk());

    // A new document using the same view, source, and physical texture
    // cannot report a draw from the previous document before its first frame.
    const auto oldImage = MountRuntimeUiImageSlot(app, 1u, windowId, slotKey, imageSlot);
    P23_E2E_CHECK(oldImage.IsOk());
    if (!oldImage) return;
    uiBind.keyA = oldImage.Value().windowLeaseId;
    uiBind.u32B = oldImage.Value().bindingGeneration;
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(505u)));
    P23_E2E_CHECK(host.PushCmd(sprite));
    P23_E2E_CHECK(host.PushCmd(uiBind));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(RuntimeUiImageWasDrawn(app, oldImage.Value(), kProjectSpriteTexGuid));
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Even a successful rebind of the same texture in the same document
    // cannot inherit the previous frame if extraction fails before publish.
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(507u)));
    P23_E2E_CHECK(host.PushCmd(sprite));
    P23_E2E_CHECK(host.PushCmd(uiBind));
    const uint64_t priorFrame = app.PresentFrameId();
    app.SetExtractFaultForTest(true);
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsErr());
    P23_E2E_CHECK(app.PresentFrameId() == priorFrame);
    P23_E2E_CHECK(!RuntimeUiImageWasDrawn(app, oldImage.Value(), kProjectSpriteTexGuid));
    host.ResetQueues();
    app.ClearLastError();
    (void)device->WaitIdle();
    P23_E2E_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    P23_E2E_CHECK(RuntimeUiImageWasDrawn(app, oldImage.Value(), kProjectSpriteTexGuid));
#endif
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u).IsOk());
    const auto replacement = MountRuntimeUiImageSlot(app, 1u, windowId, slotKey, imageSlot);
    P23_E2E_CHECK(replacement.IsOk());
    if (!replacement) return;
    P23_E2E_CHECK(replacement.Value().windowLeaseId != oldImage.Value().windowLeaseId);
    P23_E2E_CHECK(!RuntimeUiImageWasDrawn(app, replacement.Value(), kProjectSpriteTexGuid));
    P23_E2E_CHECK(!RuntimeUiImageWasDrawn(app, oldImage.Value(), kProjectSpriteTexGuid));
    uiBind.keyA = replacement.Value().windowLeaseId;
    uiBind.u32B = replacement.Value().bindingGeneration;
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(506u)));
    P23_E2E_CHECK(host.PushCmd(sprite));
    P23_E2E_CHECK(host.PushCmd(uiBind));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    P23_E2E_CHECK(RuntimeUiImageWasDrawn(app, replacement.Value(), kProjectSpriteTexGuid));
    P23_E2E_CHECK(!RuntimeUiImageWasDrawn(app, oldImage.Value(), kProjectSpriteTexGuid));
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 1u).IsOk());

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
    const auto full = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(host.PushCmd(cmd65));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.activeReceipts == 64u);
    P23_E2E_CHECK(tel.receiptOverflowRejected == full.receiptOverflowRejected + 1u);
    P23_E2E_CHECK(tel.qualityCurrentTier == full.qualityCurrentTier);
    host.ResetQueues();
    P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(5001u)));
    P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
    tel = QueryRuntimePresentationTelemetry(app);
    P23_E2E_CHECK(tel.presentationSceneNodeCount == full.presentationSceneNodeCount);
    P23_E2E_CHECK(tel.receiptOverflowRejected == full.receiptOverflowRejected + 2u);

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

    // A void RmlUi OnRender callback cannot return an error to the outer stack. Exercise
    // a real slot-draw overflow after valid slot draws, including the two existing windows.
    constexpr char kStart[] = "<rml><head><title>Budget</title></head><body>";
    constexpr char kView[] =
        "<nova-view view-key=\"preview\" input-mode=\"box\" "
        "style=\"display:block;position:absolute;width:32px;height:32px;pointer-events:auto;\"/>";
    constexpr char kEnd[] = "</body></rml>";
    constexpr size_t kCopies = 129u;
    char many[sizeof(kStart) - 1u + (sizeof(kView) - 1u) * kCopies + sizeof(kEnd)]{};
    memcpy(many, kStart, sizeof(kStart) - 1u);
    size_t at = sizeof(kStart) - 1u;
    for (size_t i = 0u; i < kCopies; ++i) {
        memcpy(many + at, kView, sizeof(kView) - 1u);
        at += sizeof(kView) - 1u;
    }
    memcpy(many + at, kEnd, sizeof(kEnd));
    P23_E2E_CHECK(MountRuntimeUiPresentationDocumentForWindow(
        app, 3u, "budget_win", Span<const UiSlotMountDesc>(&charSlot, 1u)).IsOk());
    P23_E2E_CHECK(app.PushUiWindow("budget_win", StringView(many), UiLayerMode::Overlay).IsOk());
    (void)device2->WaitIdle();
    const uint64_t beforeSlotFailure = device2->LastSubmittedToken().value;
    const auto overflow = app.RenderFrame();
    P23_E2E_CHECK(overflow.Code() == ErrorCode::OutOfCapacity);
    P23_E2E_CHECK(app.LastFrameResult().code == RuntimeFrameResultCode::Failed);
    P23_E2E_CHECK(!app.LastSubmissionToken().IsValid());
    P23_E2E_CHECK(device2->LastSubmittedToken().value == beforeSlotFailure);
    P23_E2E_CHECK(app.PresentFrameId() == frameIdBeforeFault + 1u);
    P23_E2E_CHECK(QueryRuntimePresentationTelemetry(app).uiNovaViewRenderCallbacks == cbBeforeFault + 2u);
    app.ClearLastError();
    P23_E2E_CHECK(app.PopUiWindow().IsOk());
    P23_E2E_CHECK(CloseRuntimeUiPresentationDocument(app, 3u, 0u).IsOk());
    (void)device2->WaitIdle();
    P23_E2E_CHECK(app.RenderFrame().IsOk());
    P23_E2E_CHECK(app.PresentFrameId() == frameIdBeforeFault + 2u);
    P23_E2E_CHECK(QueryRuntimePresentationTelemetry(app).uiSlotDrawsLastFrame == 2u);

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

// ----------------------------------------------------------------------------
// CORE27-E01 Regression: PresEffectBurst & PresTimeSubscribe Transactional Commit,
// Receipt Status/Handle, Invalid Parameter Rejection, Duplicate-Burst Invariance,
// Fixed-Step Rollback + Next-Valid-Op Recovery, and 0 Heap/GPU Leaks.
// ----------------------------------------------------------------------------
void RunCore27PresEffectBurstAndTimeSubscribeTest(Span<const uint8_t> popCat, Span<const uint8_t> popPayload,
                                                  bool hasFourNode) noexcept {
    using namespace nova::presentation::contract;

    const float kQuietNaN = BitsToF32(0x7FC00000u);
    const float kPosInf = BitsToF32(0x7F800000u);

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
    P23_E2E_CHECK(InitTestRuntimeApp(alloc, device.Get(), &host, app, "core27_e01", false).IsOk());
    if (!app.IsInitialized()) {
        return;
    }

    if (hasFourNode) {
        PresentationMountOptions popOpts{};
        popOpts.explicitEmptyCatalog = false;
        P23_E2E_CHECK(MountRuntimePresentationCatalog(app, popCat, popPayload, popOpts).IsOk());
    } else {
        Array<uint8_t> emptyNpac = BuildEmptyNpac32(alloc);
        PresentationMountOptions emptyOpts{};
        emptyOpts.explicitEmptyCatalog = true;
        P23_E2E_CHECK(MountRuntimePresentationCatalog(app, emptyNpac.AsSpan(), {}, emptyOpts).IsOk());
        emptyNpac.Reset();
    }

    // ------------------------------------------------------------------------
    // Part 1: PresTimeSubscribe (Entity + TweenInstance + Invalid Params + Rollback/Recovery)
    // ------------------------------------------------------------------------
    uint64_t nextReqId = 1u;

    // 1a. Stage-time invalid parameter rejections (must fail ValidatePresentationCommand & roll back step).
    {
        const RuntimePresentationTelemetry telBefore = QueryRuntimePresentationTelemetry(app);

        auto checkStageReject = [&](const ScriptPresentationCmd& badCmd, bool spawnFirst) noexcept {
            host.ResetQueues();
            if (spawnFirst) {
                P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(9001u)));
            }
            P23_E2E_CHECK(host.PushCmd(badCmd));
            const Result<void> stepRes = StepFixedIdle(app, *device);
            P23_E2E_CHECK(stepRes.IsErr());
            P23_E2E_CHECK(host.lastStageError == ErrorCode::InvalidArgument);
            app.ClearLastError();
        };

        // targetLocalRef == 0
        ScriptPresentationCmd subZeroRef{};
        subZeroRef.opcode = ScriptUnifiedOpCode::PresTimeSubscribe;
        subZeroRef.targetLocalRef = 0u;
        subZeroRef.keyA = 100u;
        subZeroRef.keyB = 200u;
        subZeroRef.u32A = 1u;
        checkStageReject(subZeroRef, true);

        // targetLocalRef out of batch range
        ScriptPresentationCmd subOobRef = subZeroRef;
        subOobRef.targetLocalRef = 2u;
        checkStageReject(subOobRef, true);

        // eventKey == 0
        ScriptPresentationCmd subZeroEvent = subZeroRef;
        subZeroEvent.targetLocalRef = 1u;
        subZeroEvent.keyA = 0u;
        checkStageReject(subZeroEvent, true);

        // subscriptionKey == 0
        ScriptPresentationCmd subZeroKey = subZeroRef;
        subZeroKey.targetLocalRef = 1u;
        subZeroKey.keyB = 0u;
        checkStageReject(subZeroKey, true);

        // playGeneration == 0
        ScriptPresentationCmd subZeroGen = subZeroRef;
        subZeroGen.targetLocalRef = 1u;
        subZeroGen.u32A = 0u;
        checkStageReject(subZeroGen, true);

        // non-finite marker time (NaN / +Inf)
        ScriptPresentationCmd subNaN = subZeroRef;
        subNaN.targetLocalRef = 1u;
        subNaN.f0 = kQuietNaN;
        checkStageReject(subNaN, true);

        ScriptPresentationCmd subInf = subZeroRef;
        subInf.targetLocalRef = 1u;
        subInf.f0 = kPosInf;
        checkStageReject(subInf, true);

        // PresEffectBurst stage-time invalid parameter rejections (targetLocalRef=0, playGen=0, scale<=0/NaN/Inf).
        ScriptPresentationCmd burstBad{};
        burstBad.opcode = ScriptUnifiedOpCode::PresEffectBurst;
        burstBad.targetLocalRef = 0u;
        burstBad.u32A = 1u;
        burstBad.u32B = 2u;
        burstBad.f2 = 1.0f;
        checkStageReject(burstBad, true);

        burstBad.targetLocalRef = 1u;
        burstBad.u32A = 0u;
        checkStageReject(burstBad, true);

        burstBad.u32A = 1u;
        burstBad.f2 = 0.0f;
        checkStageReject(burstBad, true);

        burstBad.f2 = -1.5f;
        checkStageReject(burstBad, true);

        burstBad.f2 = kQuietNaN;
        checkStageReject(burstBad, true);

        burstBad.f2 = kPosInf;
        checkStageReject(burstBad, true);

        const RuntimePresentationTelemetry telAfter = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(telAfter.committedPresentationBatches == telBefore.committedPresentationBatches);
        P23_E2E_CHECK(telAfter.committedPresentationOps == telBefore.committedPresentationOps);
        P23_E2E_CHECK(telAfter.presentationSceneNodeCount == telBefore.presentationSceneNodeCount);
        P23_E2E_CHECK(telAfter.activeReceipts == telBefore.activeReceipts);
        P23_E2E_CHECK(telAfter.logicFingerprint == telBefore.logicFingerprint);
    }

    // 1b. Fixed-step rollback of valid PresPrefabInstantiate + PresTweenSequence + PresTimeSubscribe,
    //     followed by next-valid-op recovery reusing the exact same subscriptionKey (proving 0 leaked sub state).
    {
        const RuntimePresentationTelemetry telBefore = QueryRuntimePresentationTelemetry(app);
        const uint64_t rolledBefore = app.RolledBackStepCount();

        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(9101u))); // localRef 1
        ScriptPresentationCmd tw{};
        tw.opcode = ScriptUnifiedOpCode::PresTweenSequence;
        tw.targetLocalRef = 1u;
        tw.keyA = 10u;
        tw.keyB = 1u;
        tw.u32A = static_cast<uint32_t>(ClockDomain::VisualFrame);
        tw.f0 = 0.0f;
        tw.f1 = 50.0f;
        tw.f2 = 1.0f;
        P23_E2E_CHECK(host.PushCmd(tw)); // localRef 2

        ScriptPresentationCmd subValid{};
        subValid.opcode = ScriptUnifiedOpCode::PresTimeSubscribe;
        subValid.targetLocalRef = 2u;
        subValid.keyA = 5001u;
        subValid.keyB = 7777u;
        subValid.u32A = 1u;
        subValid.u32B = static_cast<uint32_t>(ClockDomain::VisualFrame);
        subValid.f0 = 0.25f;
        P23_E2E_CHECK(host.PushCmd(subValid));

        // Poison op 4: illegal eventKey == 0 forces atomic rollback of the entire fixed step.
        ScriptPresentationCmd subBad = subValid;
        subBad.keyA = 0u;
        P23_E2E_CHECK(host.PushCmd(subBad));
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsErr());
        P23_E2E_CHECK(app.RolledBackStepCount() == rolledBefore + 1u);
        app.ClearLastError();

        const RuntimePresentationTelemetry telRolled = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(telRolled.committedPresentationBatches == telBefore.committedPresentationBatches);
        P23_E2E_CHECK(telRolled.committedPresentationOps == telBefore.committedPresentationOps);
        P23_E2E_CHECK(telRolled.presentationSceneNodeCount == telBefore.presentationSceneNodeCount);
        P23_E2E_CHECK(telRolled.activeTweenRoots == telBefore.activeTweenRoots);
        P23_E2E_CHECK(telRolled.activeReceipts == telBefore.activeReceipts);
        P23_E2E_CHECK(telRolled.logicFingerprint == telBefore.logicFingerprint);

        // Next-valid-op recovery: commit Entity + Tween + Entity sub + Tween sub (reusing subKey=7777)
        // + idempotent duplicate + conflict key + commit-time invalid parameter rejections!
        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(9101u))); // #1, localRef 1 (Entity)
        P23_E2E_CHECK(host.PushCmd(tw));                   // #2, localRef 2 (Tween)

        ScriptPresentationCmd subEntity{};
        subEntity.opcode = ScriptUnifiedOpCode::PresTimeSubscribe;
        subEntity.targetLocalRef = 1u;
        subEntity.keyA = 5000u;
        subEntity.keyB = 7776u;
        subEntity.u32A = 1u;
        subEntity.f0 = 0.10f;
        P23_E2E_CHECK(host.PushCmd(subEntity));            // #3 -> Published (Entity)
        P23_E2E_CHECK(host.PushCmd(subValid));             // #4 -> Published (Tween, subKey=7777)
        P23_E2E_CHECK(host.PushCmd(subValid));             // #5 -> Published (idempotent same handle/gen)

        // Conflict: reuse subKey=7777 on a different eventKey -> Failed / AlreadyExists.
        ScriptPresentationCmd subConflict = subValid;
        subConflict.keyA = 5002u;
        P23_E2E_CHECK(host.PushCmd(subConflict));          // #6 -> Failed / AlreadyExists

        // Commit-time rejections: wrong playGen, negative marker time, forbidden SimulationFixed domain,
        // out-of-range domain, non-zero flags, marker time overflow, and non-VFX PresEffectBurst target.
        ScriptPresentationCmd subWrongGen = subValid;
        subWrongGen.keyB = 7780u;
        subWrongGen.u32A = 99u;
        P23_E2E_CHECK(host.PushCmd(subWrongGen));          // #7 -> Failed / StaleLease

        ScriptPresentationCmd subNegTime = subValid;
        subNegTime.keyB = 7781u;
        subNegTime.f0 = -0.25f;
        P23_E2E_CHECK(host.PushCmd(subNegTime));           // #8 -> Failed / InvalidArgument

        ScriptPresentationCmd subFixedDom = subValid;
        subFixedDom.keyB = 7782u;
        subFixedDom.u32B = static_cast<uint32_t>(ClockDomain::SimulationFixed);
        P23_E2E_CHECK(host.PushCmd(subFixedDom));          // #9 -> Failed / InvalidState

        ScriptPresentationCmd subBadDom = subValid;
        subBadDom.keyB = 7783u;
        subBadDom.u32B = 99u;
        P23_E2E_CHECK(host.PushCmd(subBadDom));            // #10 -> Failed / InvalidArgument

        ScriptPresentationCmd subBadFlags = subValid;
        subBadFlags.keyB = 7784u;
        subBadFlags.flags = 1u;
        P23_E2E_CHECK(host.PushCmd(subBadFlags));          // #11 -> Failed / InvalidArgument

        ScriptPresentationCmd subOverflowTime = subValid;
        subOverflowTime.keyB = 7785u;
        subOverflowTime.f0 = 1e30f;
        P23_E2E_CHECK(host.PushCmd(subOverflowTime));      // #12 -> Failed / Overflow

        ScriptPresentationCmd burstWrongTarget{};
        burstWrongTarget.opcode = ScriptUnifiedOpCode::PresEffectBurst;
        burstWrongTarget.targetLocalRef = 1u; // Entity, not a VFX effect!
        burstWrongTarget.u32A = 1u;
        burstWrongTarget.u32B = 2u;
        burstWrongTarget.f2 = 1.0f;
        P23_E2E_CHECK(host.PushCmd(burstWrongTarget));     // #13 -> Failed / NotFound

        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        const uint64_t rStart = nextReqId;
        nextReqId += 13u;
        host.ResetQueues();
        for (uint64_t r = rStart; r < nextReqId; ++r) {
            P23_E2E_CHECK(host.PushQuery(r));
            P23_E2E_CHECK(host.PushAck(r));
        }
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        for (uint32_t i = 0u; i < 13u; ++i) {
            P23_E2E_CHECK(host.queryFound[i]);
            P23_E2E_CHECK(host.queryResults[i].IsConsistent());
        }
        // #1 Entity, #2 Tween, #3 Entity sub, #4 Tween sub, #5 Idempotent Tween sub -> Published/Ok
        for (uint32_t i = 0u; i < 5u; ++i) {
            P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
            P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
            P23_E2E_CHECK(host.queryResults[i].HasLiveResultHandle());
        }
        P23_E2E_CHECK(host.queryResults[2].resultHandle.kind == ObjectKind::Entity);
        P23_E2E_CHECK(host.queryResults[2].resultHandle.slot == host.queryResults[0].resultHandle.slot);
        P23_E2E_CHECK(host.queryResults[2].resultHandle.generation >= 1u);
        P23_E2E_CHECK(host.queryResults[2].resultHandle.playGeneration == 1u);
        P23_E2E_CHECK(host.queryResults[2].leaseVersion >= 1u);

        P23_E2E_CHECK(host.queryResults[3].resultHandle.kind == ObjectKind::TweenInstance);
        P23_E2E_CHECK(host.queryResults[3].resultHandle.slot == host.queryResults[1].resultHandle.slot);
        P23_E2E_CHECK(host.queryResults[3].resultHandle.generation >= 1u);
        P23_E2E_CHECK(host.queryResults[3].resultHandle.playGeneration ==
                      host.queryResults[1].resultHandle.playGeneration);
        P23_E2E_CHECK(host.queryResults[3].leaseVersion >= 1u);
        // Idempotent re-subscription returns identical handle & generation.
        P23_E2E_CHECK(host.queryResults[4].resultHandle == host.queryResults[3].resultHandle);

        // #6..#13 -> fail-closed with exact contract errors & invalid resultHandle!
        const ContractError expectedErrs[8] = {
            ContractError::AlreadyExists,   // #6
            ContractError::StaleLease,      // #7
            ContractError::InvalidArgument, // #8
            ContractError::InvalidState,    // #9
            ContractError::InvalidArgument, // #10
            ContractError::InvalidArgument, // #11
            ContractError::Overflow,        // #12
            ContractError::NotFound,        // #13
        };
        for (uint32_t i = 0u; i < 8u; ++i) {
            const auto& r = host.queryResults[5u + i];
            P23_E2E_CHECK(r.status == ReceiptStatus::Failed);
            P23_E2E_CHECK(r.errorCode == expectedErrs[i]);
            P23_E2E_CHECK(!r.resultHandle.IsValid());
        }
    }

    // ------------------------------------------------------------------------
    // Part 2: PresEffectBurst & PresTimeSubscribe on Live 4-Node NEF1 VFX
    //         (Commit, Receipt, Delta Particles, Duplicate-Burst Redraw/Rebind
    //          Invariance, Invalid Param Rejection, Rollback & Recovery)
    // ------------------------------------------------------------------------
    if (hasFourNode) {
        // 2a. Fixed-step rollback containing PresEffectPlay + PresEffectBurst + PresTimeSubscribe:
        //     must leave 0 VFX slots created and 0 ghost bursts!
        const RuntimePresentationTelemetry telPreRollback = QueryRuntimePresentationTelemetry(app);
        const uint64_t rolledBefore = app.RolledBackStepCount();

        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 200.0f, 160.0f)));
        ScriptPresentationCmd rbBurst{};
        rbBurst.opcode = ScriptUnifiedOpCode::PresEffectBurst;
        rbBurst.targetLocalRef = 1u;
        rbBurst.u32A = 1u;
        rbBurst.u32B = 1u;
        rbBurst.f2 = 1.25f;
        P23_E2E_CHECK(host.PushCmd(rbBurst));

        ScriptPresentationCmd rbSub{};
        rbSub.opcode = ScriptUnifiedOpCode::PresTimeSubscribe;
        rbSub.targetLocalRef = 1u;
        rbSub.keyA = 8001u;
        rbSub.keyB = 9001u;
        rbSub.u32A = 1u;
        P23_E2E_CHECK(host.PushCmd(rbSub));

        // Trigger atomic rollback with illegal SimulationFixed clock write.
        ScriptPresentationCmd poisonClock{};
        poisonClock.opcode = ScriptUnifiedOpCode::PresTimeSetRate;
        poisonClock.targetLocalRef = 1u;
        poisonClock.u32A = static_cast<uint32_t>(ClockDomain::SimulationFixed);
        poisonClock.f0 = 2.0f;
        P23_E2E_CHECK(host.PushCmd(poisonClock));

        P23_E2E_CHECK(StepFixedIdle(app, *device).IsErr());
        P23_E2E_CHECK(app.RolledBackStepCount() == rolledBefore + 1u);
        app.ClearLastError();

        const RuntimePresentationTelemetry telAfterRb = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(telAfterRb.activeCpuVfxEffects == telPreRollback.activeCpuVfxEffects);
        P23_E2E_CHECK(telAfterRb.activeCpuVfxParticles == telPreRollback.activeCpuVfxParticles);
        P23_E2E_CHECK(telAfterRb.committedPresentationBatches == telPreRollback.committedPresentationBatches);
        P23_E2E_CHECK(telAfterRb.committedPresentationOps == telPreRollback.committedPresentationOps);
        P23_E2E_CHECK(telAfterRb.logicFingerprint == telPreRollback.logicFingerprint);

        // 2b. Next-valid-op recovery: play 4-node NEF1 effect + same-batch PresEffectBurst +
        //     PresTimeSubscribe + commit-time invalid PresEffectBurst checks (zero count, wrong gen,
        //     scale overflow, non-zero flags).
        //     4-node NEF1 (120 Hz): at step 0, emitter 10=1, emitter 20=0 (first authored burst at 0.0125s = step 2),
        //     emitter 30=0, emitter 40=1 -> total 2 particles at step 0.
        //     With PresEffectBurst(count=1), on substep 1 (1/120s), emitter 20 spawns 1 explicit burst particle
        //     -> total 3 particles (proving real LiveVfx StageExplicitBurst execution!).
        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakeEffectPlayCmd(kFourNodeEffectGuid, ClockDomain::VisualFrame, 240.0f, 180.0f)));
        P23_E2E_CHECK(host.PushCmd(rbBurst)); // #2 -> Published/Ok (count=1, scale=1.25f)
        P23_E2E_CHECK(host.PushCmd(rbSub));   // #3 -> Published/Ok (subKey=9001 recovered after rollback!)

        ScriptPresentationCmd burstZeroCount = rbBurst;
        burstZeroCount.u32B = 0u;
        P23_E2E_CHECK(host.PushCmd(burstZeroCount)); // #4 -> Failed / InvalidArgument

        ScriptPresentationCmd burstWrongGen = rbBurst;
        burstWrongGen.u32A = 77u;
        P23_E2E_CHECK(host.PushCmd(burstWrongGen));  // #5 -> Failed / StaleLease

        ScriptPresentationCmd burstScaleOverflow = rbBurst;
        burstScaleOverflow.f2 = 1e38f;
        P23_E2E_CHECK(host.PushCmd(burstScaleOverflow)); // #6 -> Failed / Overflow (rolled back cleanly)

        ScriptPresentationCmd burstBadFlags = rbBurst;
        burstBadFlags.flags = 1u;
        P23_E2E_CHECK(host.PushCmd(burstBadFlags));  // #7 -> Failed / InvalidArgument

        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        const uint64_t rVfxStart = nextReqId;
        nextReqId += 7u;
        host.ResetQueues();
        for (uint64_t r = rVfxStart; r < nextReqId; ++r) {
            P23_E2E_CHECK(host.PushQuery(r));
            P23_E2E_CHECK(host.PushAck(r));
        }
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
        for (uint32_t i = 0u; i < 7u; ++i) {
            P23_E2E_CHECK(host.queryFound[i]);
            P23_E2E_CHECK(host.queryResults[i].IsConsistent());
        }
        // #1 PresEffectPlay, #2 PresEffectBurst, #3 PresTimeSubscribe -> Published / Ok with valid handles!
        for (uint32_t i = 0u; i < 3u; ++i) {
            P23_E2E_CHECK(host.queryResults[i].status == ReceiptStatus::Published);
            P23_E2E_CHECK(host.queryResults[i].errorCode == ContractError::Ok);
            P23_E2E_CHECK(host.queryResults[i].HasLiveResultHandle());
            P23_E2E_CHECK(host.queryResults[i].resultHandle.kind == ObjectKind::EffectInstance);
        }
        const uint64_t fxInstId = static_cast<uint64_t>(host.queryResults[0].resultHandle.slot);
        const uint32_t fxPlayGen = host.queryResults[0].resultHandle.playGeneration;
        P23_E2E_CHECK(fxInstId > 0u && fxPlayGen == 1u);
        P23_E2E_CHECK(host.queryResults[1].resultHandle.slot == static_cast<uint32_t>(fxInstId));
        P23_E2E_CHECK(host.queryResults[1].resultHandle.playGeneration == fxPlayGen);
        P23_E2E_CHECK(host.queryResults[2].resultHandle.slot == static_cast<uint32_t>(fxInstId));
        P23_E2E_CHECK(host.queryResults[2].resultHandle.playGeneration == fxPlayGen);
        P23_E2E_CHECK(host.queryResults[2].resultHandle.generation >= 1u);
        P23_E2E_CHECK(host.queryResults[2].leaseVersion >= 1u);

        // #4..#7 -> fail-closed receipts with invalid handles!
        const ContractError vfxErrs[4] = {
            ContractError::InvalidArgument,
            ContractError::StaleLease,
            ContractError::Overflow,
            ContractError::InvalidArgument,
        };
        for (uint32_t i = 0u; i < 4u; ++i) {
            const auto& r = host.queryResults[3u + i];
            P23_E2E_CHECK(r.status == ReceiptStatus::Failed);
            P23_E2E_CHECK(r.errorCode == vfxErrs[i]);
            P23_E2E_CHECK(!r.resultHandle.IsValid());
        }

        // 2c. Duplicate-burst invariance:
        //     - 3 zero-delta RenderFrame() redraws BEFORE any substep must NOT consume the pending burst
        //       (particles remain at initial step-0 count = 2).
        host.ResetQueues();
        RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
        P23_E2E_CHECK(tel.activeCpuVfxParticles == 2u);
        for (int r = 0; r < 3; ++r) {
            (void)device->WaitIdle();
            P23_E2E_CHECK(app.RenderFrame().IsOk());
            tel = QueryRuntimePresentationTelemetry(app);
            P23_E2E_CHECK(tel.activeCpuVfxParticles == 2u);
        }

        //     - Advance 1 substep (1/120 s): pending explicit burst is consumed ONCE -> particles jump 2 -> 3!
        (void)device->WaitIdle();
        P23_E2E_CHECK(app.AdvanceFrame(1.0 / 120.0).IsOk());
        tel = QueryRuntimePresentationTelemetry(app);
        P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
        P23_E2E_CHECK(tel.activeCpuVfxParticles == 3u);
        P23_E2E_CHECK(tel.extractedCpuVfxQuads >= 2u);
        const uint32_t quadsAfterBurst = tel.extractedCpuVfxQuads;

        //     - 3 zero-delta RenderFrame() redraws AFTER burst consumption -> 0 duplicate bursts!
        for (int r = 0; r < 3; ++r) {
            (void)device->WaitIdle();
            P23_E2E_CHECK(app.RenderFrame().IsOk());
            tel = QueryRuntimePresentationTelemetry(app);
            P23_E2E_CHECK(tel.activeCpuVfxParticles == 3u);
            P23_E2E_CHECK(tel.extractedCpuVfxQuads == quadsAfterBurst);
        }

        //     - Device-lost + RebindDevice recovery -> 0 duplicate bursts & 0 GPU leaks!
        (void)device->WaitIdle();
        app.OnDeviceLost();
        device->Poll();
        device->CollectGarbage();
        P23_E2E_CHECK(device->Stats().liveResources == 0u);
        Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, devDesc);
        P23_E2E_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
        if (dev2Res.IsOk()) {
            device = std::move(dev2Res.Value());
            P23_E2E_CHECK(app.RebindDevice(device.Get()).IsOk());
            (void)device->WaitIdle();
            P23_E2E_CHECK(app.RenderFrame().IsOk());
            tel = QueryRuntimePresentationTelemetry(app);
            P23_E2E_CHECK(tel.activeCpuVfxEffects == 1u);
            P23_E2E_CHECK(tel.activeCpuVfxParticles == 3u);
            P23_E2E_CHECK(tel.extractedCpuVfxQuads == quadsAfterBurst);
        }

        // 2d. Cross-step PresEffectBurst via keyA=instId, then release effect & verify stale burst -> NotFound.
        host.ResetQueues();
        P23_E2E_CHECK(host.PushCmd(MakePrefabCmd(9102u))); // localRef 1 for batch validation
        ScriptPresentationCmd crossBurst{};
        crossBurst.opcode = ScriptUnifiedOpCode::PresEffectBurst;
        crossBurst.targetLocalRef = 1u;
        crossBurst.keyA = fxInstId;
        crossBurst.u32A = fxPlayGen;
        crossBurst.u32B = 1u;
        crossBurst.f2 = 1.0f;
        P23_E2E_CHECK(host.PushCmd(crossBurst)); // Published / Ok

        ScriptPresentationCmd releaseFx{};
        releaseFx.opcode = ScriptUnifiedOpCode::PresEffectRelease;
        releaseFx.keyA = fxInstId;
        releaseFx.u32A = fxPlayGen;
        P23_E2E_CHECK(host.PushCmd(releaseFx));  // Published / Ok

        P23_E2E_CHECK(host.PushCmd(crossBurst)); // Failed / NotFound (released!)
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());

        const uint64_t rCrossStart = nextReqId;
        nextReqId += 4u;
        host.ResetQueues();
        for (uint64_t r = rCrossStart; r < nextReqId; ++r) {
            P23_E2E_CHECK(host.PushQuery(r));
            P23_E2E_CHECK(host.PushAck(r));
        }
        P23_E2E_CHECK(StepFixedIdle(app, *device).IsOk());
        P23_E2E_CHECK(host.queryFound[1] && host.queryResults[1].status == ReceiptStatus::Published &&
                      host.queryResults[1].errorCode == ContractError::Ok &&
                      host.queryResults[1].resultHandle.slot == static_cast<uint32_t>(fxInstId));
        P23_E2E_CHECK(host.queryFound[2] && host.queryResults[2].status == ReceiptStatus::Published);
        P23_E2E_CHECK(host.queryFound[3] && host.queryResults[3].status == ReceiptStatus::Failed &&
                      host.queryResults[3].errorCode == ContractError::NotFound &&
                      !host.queryResults[3].resultHandle.IsValid());
    }

    // ------------------------------------------------------------------------
    // Part 3: Clean Teardown & Strict 0 Heap / 0 GPU Leak Check
    // ------------------------------------------------------------------------
    app.Shutdown();
    P23_E2E_CHECK(!app.IsInitialized());
    P23_E2E_CHECK(!app.HasRetainedMemory());
    device->CompleteAllSubmissions();
    device->Poll();
    device->CollectGarbage();
    P23_E2E_CHECK(device->Stats().liveResources == 0u);
    device.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);
    P23_E2E_CHECK(heapAlloc.InvalidDeallocationCount() == 0u);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 1 && argc != 3 && argc != 5 && argc != 7) {
        puts("Expected zero to three catalog/payload pairs.");
        return 2;
    }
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
    if (argc == 1) {
        P23_E2E_CHECK(BuildFallbackNrg1Npac(alloc, kProjectSpriteTexGuid, popCat, popPayload));
    } else {
        loadedExternalFourNode = ReadWholeFile(argv[1], alloc, popCat) && ReadWholeFile(argv[2], alloc, popPayload);
        if (!loadedExternalFourNode) {
            puts("FAIL supplied catalog or payload missing");
            app.Shutdown();
            return 1;
        }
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
    if (scriptHost.hasFourNodeEffect) {
        RunAttachedVfxTest(popCat.AsSpan(), popPayload.AsSpan(), AnchorCase::Moving);
        RunAttachedVfxTest(popCat.AsSpan(), popPayload.AsSpan(), AnchorCase::FirstFrameDebt);
        RunAttachedVfxTest(popCat.AsSpan(), popPayload.AsSpan(), AnchorCase::Overload);
        RunAttachedVfxTest(popCat.AsSpan(), popPayload.AsSpan(), AnchorCase::DenseRefusal);
    }
    if (scriptHost.hasFourNodeEffect) RunTd024RetainedCpuVfxTest(popCat.AsSpan(), popPayload.AsSpan());
    RunTd029UiParticleTimingTest(popCat.AsSpan(), popPayload.AsSpan(), scriptHost.hasFourNodeEffect);
    if (argc >= 5) {
        Array<uint8_t> mixedCat(alloc);
        Array<uint8_t> mixedPayload(alloc);
        P23_E2E_CHECK(ReadWholeFile(argv[3], alloc, mixedCat) && ReadWholeFile(argv[4], alloc, mixedPayload));
        RunTd029UiParticleTimingTest(mixedCat.AsSpan(), mixedPayload.AsSpan(), true, kSixtyHzEffectGuid);
        RunTd029MixedStepTest(mixedCat.AsSpan(), mixedPayload.AsSpan());
    }
    if (argc == 7) {
        Array<uint8_t> debtCat(alloc);
        Array<uint8_t> debtPayload(alloc);
        const bool loaded = ReadWholeFile(argv[5], alloc, debtCat) && ReadWholeFile(argv[6], alloc, debtPayload);
        P23_E2E_CHECK(loaded);
        if (loaded) RunAttachedVfxTest(debtCat.AsSpan(), debtPayload.AsSpan(), AnchorCase::LongDebt);
    }
    RunTd026FailClosedDispatchTest();
    RunTd027ReceiptSaturationTest();
    RunTd030MultiWindowAndDeferredHitTest();
    RunCore27PresEffectBurstAndTimeSubscribeTest(popCat.AsSpan(), popPayload.AsSpan(), scriptHost.hasFourNodeEffect);

    // ------------------------------------------------------------------------
    // 10. CORE-40 + CORE-50 Combined Frame, Tail-Fault Zero-Double-Step Recovery,
    //     Pause/Suspend Split, Locale Switch, Modal Guard & DEFECT-CORE50-01 Rebind Slope
    // ------------------------------------------------------------------------
    {
        using namespace nova::presentation::contract;
        HeapAllocator coreHeap;
        AllocatorContext coreAlloc = coreHeap.Context();
        DeviceDesc coreDevDesc{};
        coreDevDesc.backend = BackendType::Null;
        coreDevDesc.uploadRingBytes = 4u * 1024u * 1024u;
        Result<Unique<NullDevice>> coreDevRes = NullDevice::Create(coreAlloc, coreDevDesc);
        P23_E2E_CHECK(coreDevRes.IsOk() && static_cast<bool>(coreDevRes.Value()));
        if (coreDevRes.IsOk()) {
            Unique<NullDevice> curDev = std::move(coreDevRes.Value());
            LivePresentationScriptHost coreHost{};
            coreHost.hasFourNodeEffect = scriptHost.hasFourNodeEffect;
            Runtime2DApp coreApp{};
            ProjectConfig coreCfg{};
            coreCfg.allocator = coreAlloc;
            coreCfg.device = curDev.Get();
            coreCfg.scriptHost = &coreHost;
            coreCfg.gameId = StringView("core40_50_e2e");
            coreCfg.initialSceneName = StringView("stage_01");
            coreCfg.initialLocale = StringView("zh-Hans");
            coreCfg.zhHansCsvOverride = StringView("key,text,args,note\nhud.title,组合回归,,HUD\n");
            coreCfg.enUsCsvOverride = StringView("key,text,args,note\nhud.title,Combined Regression,,HUD\n");
            coreCfg.width = 640u;
            coreCfg.height = 384u;
            coreCfg.enableUi = true;
            coreCfg.headless = false;
            coreCfg.workerThreadCount = 0u;
            coreCfg.simulationMode = SimulationMode::ScriptDriven;
            coreCfg.simulationModeExplicit = true;
            coreCfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            coreCfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
            P23_E2E_CHECK(coreApp.Initialize(coreCfg).IsOk());
            if (coreApp.IsInitialized()) {
                P23_E2E_CHECK(coreApp.GetLocalizedText(StringView("hud.title")).Equals(StringView("组合回归")));

                PresentationMountOptions coreMountOpts{};
                coreMountOpts.explicitEmptyCatalog = false;
                P23_E2E_CHECK(
                    MountRuntimePresentationCatalog(coreApp, popCat.AsSpan(), popPayload.AsSpan(), coreMountOpts).IsOk());

                uint8_t px4x4[4u * 4u * 4u]{};
                for (size_t i = 0u; i < sizeof(px4x4); i += 4u) {
                    px4x4[i + 0u] = 240u;
                    px4x4[i + 1u] = 180u;
                    px4x4[i + 2u] = 60u;
                    px4x4[i + 3u] = 255u;
                }
                P23_E2E_CHECK(coreApp.RegisterProjectTextureRGBA8(kProjectSpriteTexGuid, 4u, 4u,
                                                                  Span<const uint8_t>(px4x4, sizeof(px4x4)))
                                  .IsOk());

                Result<uint32_t> rtA = CreateRuntimeOffscreenTarget(coreApp, 128u, 128u);
                Result<uint32_t> rtB = CreateRuntimeOffscreenTarget(coreApp, 96u, 96u);
                P23_E2E_CHECK(rtA.IsOk() && rtB.IsOk());
                if (rtA.IsOk() && rtB.IsOk()) {
                    UiSlotMountDesc sA{};
                    sA.viewKey = StringView("preview");
                    sA.targetSlot = rtA.Value();
                    sA.worldSpaceSource = true;
                    sA.interactive = true;
                    sA.sourceWidth = 128.0f;
                    sA.sourceHeight = 128.0f;
                    UiSlotMountDesc sB{};
                    sB.viewKey = StringView("preview");
                    sB.targetSlot = rtB.Value();
                    sB.worldSpaceSource = true;
                    sB.interactive = true;
                    sB.sourceWidth = 96.0f;
                    sB.sourceHeight = 96.0f;
                    P23_E2E_CHECK(MountRuntimeUiPresentationDocumentForWindow(
                                      coreApp, 1u, StringView("char_win"), Span<const UiSlotMountDesc>(&sA, 1u))
                                      .IsOk());
                    P23_E2E_CHECK(MountRuntimeUiPresentationDocumentForWindow(
                                      coreApp, 2u, StringView("shop_win"), Span<const UiSlotMountDesc>(&sB, 1u))
                                      .IsOk());
                    P23_E2E_CHECK(coreApp.PushUiWindow(StringView("char_win"), StringView(kCharWinPreviewRml),
                                                       UiLayerMode::Overlay)
                                      .IsOk());
                    P23_E2E_CHECK(coreApp.PushUiWindow(StringView("shop_win"), StringView(kShopWinPreviewRml),
                                                       UiLayerMode::Overlay)
                                      .IsOk());

                    OffscreenCameraConfig camA{};
                    camA.position = Vec2(200.0f, 160.0f);
                    camA.renderLivePresentation = true;
                    OffscreenCameraConfig camB{};
                    camB.position = Vec2(420.0f, 220.0f);
                    camB.renderLivePresentation = false;
                    P23_E2E_CHECK(SetRuntimeOffscreenTargetCamera(coreApp, rtA.Value(), camA).IsOk());
                    P23_E2E_CHECK(SetRuntimeOffscreenTargetCamera(coreApp, rtB.Value(), camB).IsOk());

                    coreHost.mode = LivePresentationScriptHost::Mode::EmitFullPresentationBatch;
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.AdvanceFrame(1.0 / 60.0).IsOk());
                    coreHost.mode = LivePresentationScriptHost::Mode::Idle;
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.AdvanceFrame(1.0 / 60.0).IsOk());

                    // F1a: StageExtract fault on RenderFrame -> 0 double-stepping on recovery.
                    const uint64_t presBeforeF1a = coreApp.PresentFrameId();
                    const RuntimePresentationTelemetry telBeforeF1a = QueryRuntimePresentationTelemetry(coreApp);
                    coreApp.SetExtractFaultForTest(true);
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().IsErr());
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF1a);
                    coreApp.ClearLastError();
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().IsOk());
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF1a + 1u);
                    const RuntimePresentationTelemetry telAfterF1a = QueryRuntimePresentationTelemetry(coreApp);
                    P23_E2E_CHECK(telAfterF1a.worldVisualAdvances == telBeforeF1a.worldVisualAdvances);
                    P23_E2E_CHECK(telAfterF1a.uiUnscaledAdvances == telBeforeF1a.uiUnscaledAdvances);
                    P23_E2E_CHECK(telAfterF1a.acceptedVfxLocalSteps == telBeforeF1a.acceptedVfxLocalSteps);

                    // F1b: StageExtract fault on AdvanceFrame -> StageUpdate commits 1 step, RenderFrame recovers with 0 extra steps.
                    const uint64_t simBeforeF1b = coreApp.CommittedStepCount();
                    const uint64_t presBeforeF1b = coreApp.PresentFrameId();
                    coreApp.SetExtractFaultForTest(true);
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.AdvanceFrame(1.0 / 60.0).IsErr());
                    P23_E2E_CHECK(coreApp.CommittedStepCount() == simBeforeF1b + 1u);
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF1b);
                    const RuntimePresentationTelemetry telMidF1b = QueryRuntimePresentationTelemetry(coreApp);
                    coreApp.ClearLastError();
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().IsOk());
                    P23_E2E_CHECK(coreApp.CommittedStepCount() == simBeforeF1b + 1u);
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF1b + 1u);
                    const RuntimePresentationTelemetry telAfterF1b = QueryRuntimePresentationTelemetry(coreApp);
                    P23_E2E_CHECK(telAfterF1b.worldVisualAdvances == telMidF1b.worldVisualAdvances);
                    P23_E2E_CHECK(telAfterF1b.uiUnscaledAdvances == telMidF1b.uiUnscaledAdvances);
                    P23_E2E_CHECK(telAfterF1b.acceptedVfxLocalSteps == telMidF1b.acceptedVfxLocalSteps);

                    // F2/F3/F4/F5: Offscreen upload fault, RenderGraph preflight & segment faults, post-submit publish fault.
                    camA.position.x += 8.0f;
                    camB.position.x += 12.0f;
                    P23_E2E_CHECK(SetRuntimeOffscreenTargetCamera(coreApp, rtA.Value(), camA).IsOk());
                    P23_E2E_CHECK(SetRuntimeOffscreenTargetCamera(coreApp, rtB.Value(), camB).IsOk());
                    SetRuntimeOffscreenUploadFaultForTest(coreApp, rtB.Value(), true);
                    curDev->CompleteAllSubmissions();
                    const uint64_t presBeforeF2 = coreApp.PresentFrameId();
                    const Result<void> f2Res = coreApp.RenderFrame();
                    P23_E2E_CHECK(f2Res.IsErr() && f2Res.Code() == ErrorCode::IOError && f2Res.GetError().position == rtB.Value());
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF2);
                    coreApp.ClearLastError();

                    coreApp.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::InjectFeedbackLoopDecl);
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().IsErr());
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF2);
                    coreApp.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::FailSecondSegmentPreSubmit);
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().IsErr());
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF2);
                    coreApp.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
                    coreApp.ClearLastError();

                    coreApp.SetOffscreenPublishOrdinalFaultForTest(1u);
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().Code() == ErrorCode::StaleLease);
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF2);
                    coreApp.ClearLastError();
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.RenderFrame().IsOk());
                    P23_E2E_CHECK(coreApp.PresentFrameId() == presBeforeF2 + 1u);

                    // Pause split-domain + HostSuspend + Locale switch/rollback.
                    coreApp.SetPaused(true);
                    const uint64_t simPaused = coreApp.CommittedStepCount();
                    const RuntimePresentationTelemetry telPaused0 = QueryRuntimePresentationTelemetry(coreApp);
                    for (uint32_t pf = 0u; pf < 3u; ++pf) {
                        curDev->CompleteAllSubmissions();
                        P23_E2E_CHECK(coreApp.AdvanceFrame(1.0 / 60.0).IsOk());
                    }
                    const RuntimePresentationTelemetry telPaused1 = QueryRuntimePresentationTelemetry(coreApp);
                    P23_E2E_CHECK(coreApp.CommittedStepCount() == simPaused);
                    P23_E2E_CHECK(telPaused1.worldVisualAdvances == telPaused0.worldVisualAdvances);
                    P23_E2E_CHECK(telPaused1.uiUnscaledAdvances == telPaused0.uiUnscaledAdvances + 3u);

                    P23_E2E_CHECK(coreApp.SetSuspendReason(HostSuspendReason::HostSuspend, true, 1000u).IsOk());
                    curDev->CompleteAllSubmissions();
                    P23_E2E_CHECK(coreApp.AdvanceFrame(1.0 / 60.0).IsOk());
                    P23_E2E_CHECK(QueryRuntimePresentationTelemetry(coreApp).uiUnscaledAdvances == telPaused1.uiUnscaledAdvances);
                    P23_E2E_CHECK(coreApp.SetSuspendReason(HostSuspendReason::HostSuspend, false, 2000u).IsOk());
                    coreApp.SetPaused(false);

                    P23_E2E_CHECK(coreApp.SetLocale(StringView("xx-INVALID")).IsErr());
                    P23_E2E_CHECK(coreApp.GetLocalizedText(StringView("hud.title")).Equals(StringView("组合回归")));
                    P23_E2E_CHECK(coreApp.SetLocale(StringView("en-US")).IsOk());
                    P23_E2E_CHECK(coreApp.GetLocalizedText(StringView("hud.title")).Equals(StringView("Combined Regression")));

                    // F6 + DEFECT-CORE50-01: partial rebuild fault (0 GPU leaks) + 18-cycle rebind slope == 0 B.
                    curDev->CompleteAllSubmissions();
                    coreApp.OnDeviceLost();
                    curDev->Poll();
                    curDev->CollectGarbage();
                    P23_E2E_CHECK(curDev->Stats().liveResources == 0u);
                    {
                        Result<Unique<NullDevice>> failDevRes = NullDevice::Create(coreAlloc, coreDevDesc);
                        P23_E2E_CHECK(failDevRes.IsOk());
                        if (failDevRes.IsOk()) {
                            SetRuntimeOffscreenRebuildOrdinalFaultForTest(coreApp, 1u, true);
                            P23_E2E_CHECK(coreApp.RebindDevice(failDevRes.Value().Get()).Code() == ErrorCode::OutOfMemory);
                            P23_E2E_CHECK(coreApp.IsDeviceLost());
                            failDevRes.Value()->CompleteAllSubmissions();
                            failDevRes.Value()->Poll();
                            failDevRes.Value()->CollectGarbage();
                            P23_E2E_CHECK(failDevRes.Value()->Stats().liveResources == 0u);
                        }
                    }

                    uint64_t coreBytesC6 = 0u;
                    uint64_t coreBytesC12 = 0u;
                    uint64_t coreBytesC18 = 0u;
                    for (uint32_t cyc = 1u; cyc <= 18u; ++cyc) {
                        if (cyc > 1u) {
                            curDev->CompleteAllSubmissions();
                            coreApp.OnDeviceLost();
                            curDev->Poll();
                            curDev->CollectGarbage();
                            P23_E2E_CHECK(curDev->Stats().liveResources == 0u);
                        }
                        Result<Unique<NullDevice>> nxt = NullDevice::Create(coreAlloc, coreDevDesc);
                        P23_E2E_CHECK(nxt.IsOk());
                        if (nxt.IsErr()) break;
                        P23_E2E_CHECK(coreApp.RebindDevice(nxt.Value().Get()).IsOk());
                        curDev = std::move(nxt.Value());
                        camA.position.x = 200.0f + static_cast<float>(cyc % 4u);
                        P23_E2E_CHECK(SetRuntimeOffscreenTargetCamera(coreApp, rtA.Value(), camA).IsOk());
                        curDev->CompleteAllSubmissions();
                        P23_E2E_CHECK(coreApp.RenderFrame().IsOk());
                        curDev->CompleteAllSubmissions();
                        curDev->Poll();
                        curDev->CollectGarbage();
                        const Result<OffscreenSlotHitInfo> clickA =
                            ClickRuntimeNovaViewLogical(coreApp, Vec2(64.0f, 64.0f), 200u + cyc);
                        P23_E2E_CHECK(clickA.IsOk() && clickA.Value().hit && clickA.Value().hasWorldPoint);
                        if (cyc == 6u) coreBytesC6 = coreHeap.ActiveBytes();
                        if (cyc == 12u) coreBytesC12 = coreHeap.ActiveBytes();
                        if (cyc == 18u) coreBytesC18 = coreHeap.ActiveBytes();
                    }
                    P23_E2E_CHECK(coreBytesC6 > 0u);
                    P23_E2E_CHECK(coreBytesC12 == coreBytesC6);
                    P23_E2E_CHECK(coreBytesC18 == coreBytesC12);
                    printf("CORE40_50_E2E_SOAK cycles=18 c6=%llu c12=%llu c18=%llu delta12=%lld\n",
                           static_cast<unsigned long long>(coreBytesC6),
                           static_cast<unsigned long long>(coreBytesC12),
                           static_cast<unsigned long long>(coreBytesC18),
                           static_cast<long long>(coreBytesC18) - static_cast<long long>(coreBytesC6));
                }
                coreApp.Shutdown();
                P23_E2E_CHECK(!coreApp.HasRetainedMemory());
            }
            curDev->CompleteAllSubmissions();
            curDev->Poll();
            curDev->CollectGarbage();
            P23_E2E_CHECK(curDev->Stats().liveResources == 0u);
            curDev.Reset();
        }
        P23_E2E_CHECK(coreHeap.ActiveCount() == 0u);
        P23_E2E_CHECK(coreHeap.ActiveBytes() == 0u);
        P23_E2E_CHECK(coreHeap.InvalidDeallocationCount() == 0u);
    }

    popCat.Reset();
    popPayload.Reset();
    emptyNpac.Reset();
    P23_E2E_CHECK(heapAlloc.ActiveCount() == 0u);
    P23_E2E_CHECK(heapAlloc.ActiveBytes() == 0u);

    if (g_failures == 0) {
        printf("PASS nova_p23_live_runtime_e2e (4node=%d nef1=%u vfxQuads=%u spriteSegs=%u novaViewCb=%u qWin=%u/%u leaks=%llu)\n",
               scriptHost.hasFourNodeEffect ? 1 : 0, tel.decodedNef1Count, tel.extractedCpuVfxQuads,
               tel.extractedSpriteSegments, tel.uiNovaViewRenderCallbacks, tel.qualityGpuUnavailableWindows,
               tel.qualityEvaluatedWindows, static_cast<unsigned long long>(heapAlloc.ActiveBytes()));
        return 0;
    }
    printf("FAIL nova_p23_live_runtime_e2e (%d failures)\n", g_failures);
    return 1;
}
