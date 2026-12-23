#include "data/nef1_compiler.hpp"
#include "data/nef1_format.hpp"
#include "particle_buffer.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_plan.hpp"
#include "vfx_system.hpp"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;

struct TestCtx {
    uint32_t checks = 0u;
    uint32_t failures = 0u;
    uint32_t groups = 0u;

    void Check(bool cond, const char* expr, int line) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            fprintf(stderr, "FAIL line=%d expr=%s\n", line, expr);
        }
    }
};

#define P12_CHECK(t, cond) (t).Check(bool(cond), #cond, __LINE__)
#define P12_NEAR(t, a, b, eps) (t).Check(fabs(static_cast<double>(a) - static_cast<double>(b)) <= (eps), #a " ~= " #b, __LINE__)

// Canonical 4-node effect JSON (ab00000000000001, seed 424242, 120 Hz, effect-asset.md §2)
static const char* kFourNodeEffectJson = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000001",
  "clock": "visual",
  "stepHz": 120,
  "seed": 424242,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10, "space": "local", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.75, "size": [48, 48], "angularVelocity": 2,
      "alpha": [[0, 0], [0.5, 1], [1, 0]],
      "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    },
    {
      "emitterId": 20, "space": "world", "maxParticles": 1,
      "bursts": [{"time": 0.0125, "count": 1}, {"time": 0.2625, "count": 2}],
      "lifetime": 0.25, "size": [16, 16], "velocity": [0, -12], "speedLimit": 12,
      "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}]
    },
    {
      "emitterId": 30, "space": "world", "maxParticles": 2,
      "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
      "lifetime": 0.25, "size": [3, 3], "velocity": [6, 0],
      "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]
    },
    {
      "emitterId": 40, "space": "world", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.5, "velocity": [120, 0],
      "outputs": [{"kind": "trail", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000204",
                   "history": {"capacity": 32, "spacing": 1, "lifetime": 0.125, "width": 2, "keepTail": true}}]
    }
  ]
})JSON";

// Single-node effect using identical schema 2 format (emitters length 1)
static const char* kSingleNodeEffectJson = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000002",
  "clock": "visual",
  "stepHz": 120,
  "seed": 424242,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10, "space": "local", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.75, "size": [48, 48], "angularVelocity": 2,
      "alpha": [[0, 0], [0.5, 1], [1, 0]],
      "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    }
  ]
})JSON";

static const char* kExpectedFourNodeSha256 = "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb";

// ============================================================================
// Group 1: P12.b NEF1 Scanner, Compiler, Validator & Exact 1092B Byte Vector
// ============================================================================

void TestNef1CompileAndValidation(TestCtx& t) noexcept {
    ++t.groups;
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    {
        // 1. Scan 4-node source JSON
        Nef1Diagnostic diag{};
        Result<Nef1ScanResult> scanRes =
            ScanEffectSourceJson(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)),
                                 UINT64_C(0xab00000000000001), alloc, &diag);
        P12_CHECK(t, scanRes.IsOk());
        if (scanRes.IsOk()) {
            P12_CHECK(t, scanRes.Value().AssetGuid() == UINT64_C(0xab00000000000001));
            P12_CHECK(t, scanRes.Value().DefaultSeed() == 424242u);
            P12_CHECK(t, scanRes.Value().StepHz() == 120u);
            P12_CHECK(t, scanRes.Value().EmitterCount() == 4u);
            P12_CHECK(t, scanRes.Value().DirectDependencies().Size() == 8u); // 4 outputs * (mat + tex)
            P12_CHECK(t, scanRes.Value().DirectDependencies().Data()[7u].FieldPathView() ==
                             StringView("/emitters/3/outputs/0/texture"));
        }

        // 2. Compile 4-node effect & verify EXACT 1088B body / 1092B blob / exact SHA-256!
        Nef1CompileRequest req{};
        req.expectedGuid = UINT64_C(0xab00000000000001);
        req.qualityTier = 0u;
        req.variant = 0u;
        req.useDefaultTestReflection = true;
        req.verifyRoundTrip = true;

        Result<Nef1CompileResult> compRes =
            CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), req, alloc, &diag);
        P12_CHECK(t, compRes.IsOk());
        if (compRes.IsOk()) {
            const Nef1CompileResult& cr = compRes.Value();
            P12_CHECK(t, cr.Nef1Body().Size() == 1088u);
            P12_CHECK(t, cr.Nbl1Blob().Size() == 1092u);

            char hex[65]{};
            FormatSha256Hex(cr.EnvelopeSha256(), hex);
            P12_CHECK(t, strcmp(hex, kExpectedFourNodeSha256) == 0);
            if (strcmp(hex, kExpectedFourNodeSha256) != 0) {
                fprintf(stderr, "Expected SHA-256 %s, got %s\n", kExpectedFourNodeSha256, hex);
            }

            // Round-trip readback digest equality
            Nef1ReadbackRequest rbReq{};
            rbReq.expectedGuid = UINT64_C(0xab00000000000001);
            rbReq.checkVariant = true;
            rbReq.expectedVariant = 0u;
            rbReq.checkQualityTier = true;
            rbReq.expectedQualityTier = 0u;
            rbReq.expectedEnvelopeSha256 = &cr.EnvelopeSha256();
            Result<Nef1Plan> rb = ReadbackValidateNef1(cr.Nbl1Blob(), rbReq, alloc, &diag);
            P12_CHECK(t, rb.IsOk());
            if (rb.IsOk()) {
                P12_CHECK(t, rb.Value().PlanDigest64() == cr.PlanDigest64());
                P12_CHECK(t, rb.Value().Groups().Size() == 3u);
                P12_CHECK(t, rb.Value().Nodes().Size() == 4u);
                P12_CHECK(t, rb.Value().Bursts().Size() == 4u);
                P12_CHECK(t, rb.Value().DeathEdges().Size() == 1u);
                P12_CHECK(t, rb.Value().AlphaKeys().Size() == 3u);
                P12_CHECK(t, rb.Value().Outputs().Size() == 4u);
                P12_CHECK(t, rb.Value().Histories().Size() == 1u);
                P12_CHECK(t, rb.Value().Deps().Size() == 6u);
                P12_CHECK(t, rb.Value().Variants().Size() == 5u);
                P12_CHECK(t, rb.Value().Header().featureBits == 15u);
                P12_CHECK(t, rb.Value().Header().maxLiveSlots == 5u);
                P12_CHECK(t, rb.Value().Header().maxHistoryPoints == 32u);
                P12_CHECK(t, rb.Value().Header().maxParentEventsPerStep == 1u);
                P12_CHECK(t, rb.Value().Header().maxCascadeBirthRequestsPerStep == 2u);
            }

            // Binary corruption vectors (effect-cook.md §5):
            // (a) Flip 1 byte without recomputing outer digest -> Envelope digest mismatch
            Array<uint8_t> corrupt(alloc);
            P12_CHECK(t, corrupt.Reserve(cr.Nbl1Blob().Size()));
            for (size_t i = 0u; i < cr.Nbl1Blob().Size(); ++i) {
                (void)corrupt.TryPushBack(cr.Nbl1Blob().Data()[i]);
            }
            corrupt.Data()[100u] ^= 0x01u;
            Result<Nef1Plan> r1 =
                ValidateAndReadNef1Envelope(corrupt.AsSpan(), alloc, &cr.EnvelopeSha256(), &diag);
            P12_CHECK(t, r1.IsErr() && diag.stage == Nef1DiagStage::Envelope);

            // (b) Offset 132 in body (V count: 5 -> 6) -> rejected in Structure remaining-bytes check
            for (size_t i = 0u; i < cr.Nbl1Blob().Size(); ++i) {
                corrupt.Data()[i] = cr.Nbl1Blob().Data()[i];
            }
            corrupt.Data()[kNbl1EnvelopeBytes + 132u] = 6u;
            Result<Nef1Plan> r2 = ValidateAndReadNef1Envelope(corrupt.AsSpan(), alloc, nullptr, &diag);
            P12_CHECK(t, r2.IsErr() && diag.stage == Nef1DiagStage::Structure &&
                             diag.TableNameView() == StringView("V") && diag.byteOffset == 132u);

            // (c) Offset 752 in body (O[3].V.first: 4 -> 5) -> rejected in Structure V-span check
            for (size_t i = 0u; i < cr.Nbl1Blob().Size(); ++i) {
                corrupt.Data()[i] = cr.Nbl1Blob().Data()[i];
            }
            corrupt.Data()[kNbl1EnvelopeBytes + 752u] = 5u;
            Result<Nef1Plan> r3 = ValidateAndReadNef1Envelope(corrupt.AsSpan(), alloc, nullptr, &diag);
            P12_CHECK(t, r3.IsErr() && diag.stage == Nef1DiagStage::Structure &&
                             diag.TableNameView() == StringView("O") && diag.rowIndex == 3u &&
                             diag.byteOffset == 752u);

            // (d) Offset 174 in body (G[1].semanticCandidates: 5 -> 7) -> rejected in Semantic death-dep check
            for (size_t i = 0u; i < cr.Nbl1Blob().Size(); ++i) {
                corrupt.Data()[i] = cr.Nbl1Blob().Data()[i];
            }
            corrupt.Data()[kNbl1EnvelopeBytes + 174u] = 7u;
            Result<Nef1Plan> r4 = ValidateAndReadNef1Envelope(corrupt.AsSpan(), alloc, nullptr, &diag);
            P12_CHECK(t, r4.IsErr() && diag.stage == Nef1DiagStage::Semantic &&
                             diag.TableNameView() == StringView("G") && diag.rowIndex == 1u &&
                             diag.byteOffset == 174u);

            // (e) Non-zero reserved header byte -> rejected in Structure check
            for (size_t i = 0u; i < cr.Nbl1Blob().Size(); ++i) {
                corrupt.Data()[i] = cr.Nbl1Blob().Data()[i];
            }
            corrupt.Data()[kNbl1EnvelopeBytes + 60u] = 1u;
            Result<Nef1Plan> r5 = ValidateAndReadNef1Envelope(corrupt.AsSpan(), alloc, nullptr, &diag);
            P12_CHECK(t, r5.IsErr() && diag.stage == Nef1DiagStage::Structure);
        }

        // 3. Single-node schema 2 compiles & round-trips cleanly
        Nef1CompileRequest singleReq{};
        singleReq.expectedGuid = UINT64_C(0xab00000000000002);
        singleReq.useDefaultTestReflection = true;
        singleReq.verifyRoundTrip = true;
        Result<Nef1CompileResult> singleComp = CompileEffectSourceToNef1(
            StringView(kSingleNodeEffectJson, strlen(kSingleNodeEffectJson)), singleReq, alloc, &diag);
        P12_CHECK(t, singleComp.IsOk() && singleComp.Value().VerifiedPlan().Nodes().Size() == 1u);

        // 4. Negative source cases:
        // (a) Parent 99 -> exact path /emitters/2/onDeath/source, node 30, badValue 99, non-zero byteOffset
        static const char* kParent99Json = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":424242,"mode":"auto","recovery":"continuous",
          "emitters":[
            {"emitterId":10,"space":"local","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":0.75,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]},
            {"emitterId":20,"space":"world","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":0.25,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000202"}]},
            {"emitterId":30,"space":"world","maxParticles":2,"onDeath":{"source":99,"count":2,"inheritVelocity":0.5},"lifetime":0.25,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000203"}]}
          ]
        })JSON";
        Result<Nef1ScanResult> badParent =
            ScanEffectSourceJson(StringView(kParent99Json, strlen(kParent99Json)), 0u, alloc, &diag);
        P12_CHECK(t, badParent.IsErr());
        P12_CHECK(t, diag.emitterId == 30u && diag.badValue == 99u && diag.byteOffset > 0u);
        P12_CHECK(t, diag.FieldPathView() == StringView("/emitters/2/onDeath/source"));

        // (b) NaN / Inf rejection
        static const char* kNanJson = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,"mode":"auto","recovery":"continuous",
          "emitters":[{"emitterId":10,"space":"world","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":1,"velocity":[NaN,0],"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]
        })JSON";
        P12_CHECK(t, ScanEffectSourceJson(StringView(kNanJson, strlen(kNanJson)), 0u, alloc, &diag).IsErr());

        static const char* kInfJson = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,"mode":"auto","recovery":"continuous",
          "emitters":[{"emitterId":10,"space":"world","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":1,"velocity":[1e999,0],"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]
        })JSON";
        P12_CHECK(t, ScanEffectSourceJson(StringView(kInfJson, strlen(kInfJson)), 0u, alloc, &diag).IsErr());

        // (c) Duplicate output rejection
        static const char* kDupOutJson = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,"mode":"auto","recovery":"continuous",
          "emitters":[{"emitterId":10,"space":"world","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":1,"outputs":[
            {"kind":"quad","order":1,"material":"ab00000000000101","texture":"ab00000000000201"},
            {"kind":"quad","order":1,"material":"ab00000000000101","texture":"ab00000000000201"}
          ]}]
        })JSON";
        P12_CHECK(t, ScanEffectSourceJson(StringView(kDupOutJson, strlen(kDupOutJson)), 0u, alloc, &diag).IsErr());

        // (d) Cycle rejection (20 -> 30 -> 20) with ID chain
        static const char* kCycleJson = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,"mode":"auto","recovery":"continuous",
          "emitters":[
            {"emitterId":20,"space":"world","maxParticles":1,"onDeath":{"source":30,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]},
            {"emitterId":30,"space":"world","maxParticles":1,"onDeath":{"source":20,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000202"}]}
          ]
        })JSON";
        P12_CHECK(t, ScanEffectSourceJson(StringView(kCycleJson, strlen(kCycleJson)), 0u, alloc, &diag).IsErr());
        P12_CHECK(t, diag.idChainCount >= 3u);

        // (e) Cascade depth > 2 rejection (10 -> 20 -> 30 -> 40 = depth 3)
        static const char* kDepth3Json = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,"mode":"auto","recovery":"continuous",
          "emitters":[
            {"emitterId":10,"space":"world","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]},
            {"emitterId":20,"space":"world","maxParticles":1,"onDeath":{"source":10,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000202"}]},
            {"emitterId":30,"space":"world","maxParticles":1,"onDeath":{"source":20,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000203"}]},
            {"emitterId":40,"space":"world","maxParticles":1,"onDeath":{"source":30,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000204"}]}
          ]
        })JSON";
        P12_CHECK(t, ScanEffectSourceJson(StringView(kDepth3Json, strlen(kDepth3Json)), 0u, alloc, &diag).IsErr());
        P12_CHECK(t, diag.code == ErrorCode::OutOfCapacity && diag.idChainCount == 4u);

        // (f) Unregistered texture GUID -> exact path /emitters/3/outputs/0/texture
        Nef1RegisteredDep regDeps[5] = {
            {UINT64_C(0xab00000000000101), 0u, 5u, {}},
            {UINT64_C(0xab00000000000102), 0u, 5u, {}},
            {UINT64_C(0xab00000000000201), 0u, 1u, {}},
            {UINT64_C(0xab00000000000202), 0u, 1u, {}},
            {UINT64_C(0xab00000000000203), 0u, 1u, {}},
            // Missing 0204!
        };
        Nef1CompileRequest missingDepReq = req;
        missingDepReq.registeredDeps = Span<const Nef1RegisteredDep>(regDeps, 5u);
        Result<Nef1CompileResult> missingRes = CompileEffectSourceToNef1(
            StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), missingDepReq, alloc, &diag);
        P12_CHECK(t, missingRes.IsErr() && diag.code == ErrorCode::NotFound);
        P12_CHECK(t, diag.FieldPathView() == StringView("/emitters/3/outputs/0/texture") && diag.emitterId == 40u);
    }

    P12_CHECK(t, heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u &&
                     heap.CrossContextDeallocationCount() == 0u);
}

// ============================================================================
// Group 2: P12.c Exact 4-Node Trajectory (steps 0..92), 0/1/4 Substeps & Sharding
// ============================================================================

void TestFourNodeExactTrajectory(TestCtx& t) noexcept {
    ++t.groups;
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    {
        // Channel RNG exact test vector (vfx.md §4.2)
        const uint32_t words[7] = {1u, 0u, 7u, 0u, 0u, 0u, 1u};
        P12_CHECK(t, VfxChannelRngWords(words) == 0x937b451du);
        P12_CHECK(t, VfxChannelRngWord(1u, 7u, 0u, 1u) == 0x937b451du);
        P12_NEAR(t, VfxChannelRngFloat01(1u, 7u, 0u, 1u), 9665349.0 / 16777216.0, 1e-7);

        // ParticleBufferSoA::StableCompact preserves birth order
        ParticleBufferSoA buf;
        P12_CHECK(t, buf.Allocate(alloc, 4u, Attr_Position | Attr_Age | Attr_Lifetime).IsOk());
        for (uint32_t i = 0u; i < 4u; ++i) {
            uint32_t slot = 0u;
            P12_CHECK(t, buf.TryAllocateSlot(slot));
            buf.positions.Data()[slot] = Vec3(static_cast<float>(i * 10u), 0.0f, 0.0f);
        }
        const uint8_t aliveFlags[4] = {1u, 0u, 1u, 0u};
        P12_CHECK(t, buf.StableCompact(Span<const uint8_t>(aliveFlags, 4u)) == 2u);
        P12_CHECK(t, buf.aliveCount == 2u && buf.totalKilled == 2u);
        P12_NEAR(t, buf.positions.Data()[0u].x, 0.0f, 1e-6);
        P12_NEAR(t, buf.positions.Data()[1u].x, 20.0f, 1e-6);
        buf.Reset();

        // Compile 4-node NEF1 plan
        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        req.verifyRoundTrip = true;
        Result<Nef1CompileResult> comp =
            CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), req, alloc);
        P12_CHECK(t, comp.IsOk());
        const Nef1Plan& plan = comp.Value().VerifiedPlan();

        VfxInjectedCapabilities cpuCaps{};
        VfxCpuEffectInstance sim;
        P12_CHECK(t, sim.Initialize(alloc, plan, 1u, 1001u, 1u, Nef1SimMode::Auto, cpuCaps, Vec2(0.0f, 0.0f)).IsOk());

        // Step 0 checks
        P12_CHECK(t, sim.NodeParticles(0u).Size() == 1u);
        P12_CHECK(t, sim.NodeParticles(1u).Size() == 0u);
        P12_CHECK(t, sim.NodeParticles(2u).Size() == 0u);
        P12_CHECK(t, sim.NodeParticles(3u).Size() == 1u && sim.NodeTrailPoints(3u).Size() == 1u);

        uint64_t fpAt29 = 0u;
        uint64_t fpAt32 = 0u;
        uint64_t fpAt33Single = 0u;

        // Advance step-by-step 1..92 with anchor (k, 0)
        for (uint64_t step = 1u; step <= 92u; ++step) {
            const Vec2 anchor(static_cast<float>(step), 0.0f);
            P12_CHECK(t, sim.AdvanceSteps(1u, Span<const Vec2>(&anchor, 1u), 1u).IsOk());

            if (step == 2u) {
                P12_CHECK(t, sim.NodeParticles(1u).Size() == 1u);
                const VfxCpuParticle& p20 = sim.NodeParticles(1u).Data()[0u];
                P12_CHECK(t, p20.birthSeq == 0u && p20.birthStep == 2u);
                P12_NEAR(t, p20.pos.x, 1.5f, 1e-5);
                P12_NEAR(t, p20.pos.y, 0.0f, 1e-5);
                P12_CHECK(t, sim.NodeTrailPoints(3u).Size() == 3u);
            } else if (step == 15u) {
                const VfxCpuParticle& p10 = sim.NodeParticles(0u).Data()[0u];
                P12_NEAR(t, p10.rotationRad, 0.25f, 1e-5);
                P12_NEAR(t, p10.alphaMultiplier, 1.0 / 3.0, 1e-5);
            } else if (step == 29u) {
                fpAt29 = sim.ComputeStateFingerprint();
                P12_CHECK(t, fpAt29 != 0u);
            } else if (step == 31u) {
                P12_CHECK(t, sim.NodeParticles(1u).Size() == 1u);
                const VfxCpuParticle& p20 = sim.NodeParticles(1u).Data()[0u];
                P12_NEAR(t, p20.pos.x, 1.5f, 1e-4);
                P12_NEAR(t, p20.pos.y, -2.9f, 1e-4);
                P12_NEAR(t, p20.vel.x, 0.0f, 1e-5);
                P12_NEAR(t, p20.vel.y, -12.0f, 1e-5);
            } else if (step == 32u) {
                // Frozen parent death snapshot from step 31 BEFORE recycle!
                P12_CHECK(t, sim.LastStepDeathSnapshots().Size() == 1u);
                if (sim.LastStepDeathSnapshots().Size() == 1u) {
                    const VfxFrozenDeathSnapshot& d = sim.LastStepDeathSnapshots().Data()[0u];
                    P12_CHECK(t, d.parentEmitterId == 20u && d.parentBirthSeq == 0u);
                    P12_NEAR(t, d.lastAlivePos.x, 1.5f, 1e-4);
                    P12_NEAR(t, d.lastAlivePos.y, -2.9f, 1e-4);
                    P12_NEAR(t, d.lastAliveVel.y, -12.0f, 1e-5);
                }
                // Node 20 accepted birthSeq 1 at X=31.5, dropped 1
                const VfxNodeRuntimeSnapshot s20 = sim.GetNodeSnapshot(1u);
                P12_CHECK(t, s20.aliveCount == 1u && s20.acceptedTotal == 2u && s20.droppedTotal == 1u);
                P12_CHECK(t, sim.NodeParticles(1u).Data()[0u].birthSeq == 1u);
                P12_NEAR(t, sim.NodeParticles(1u).Data()[0u].pos.x, 31.5f, 1e-4);
                P12_CHECK(t, sim.NodeParticles(1u).Data()[0u].birthStep == 32u);

                // Node 30 spawned 2 sparks at OLD parent pos (1.5, -2.9), vel (6, -6), age 0 (NOT 31.5, NOT 1.55!)
                P12_CHECK(t, sim.NodeParticles(2u).Size() == 2u);
                for (uint32_t k = 0u; k < 2u; ++k) {
                    const VfxCpuParticle& p30 = sim.NodeParticles(2u).Data()[k];
                    P12_CHECK(t, p30.birthSeq == k && p30.birthStep == 32u);
                    P12_NEAR(t, p30.pos.x, 1.5f, 1e-4);
                    P12_NEAR(t, p30.pos.y, -2.9f, 1e-4);
                    P12_NEAR(t, p30.vel.x, 6.0f, 1e-5);
                    P12_NEAR(t, p30.vel.y, -6.0f, 1e-5);
                }

                // 0-substep redraw after step 32 MUST be strict no-op!
                fpAt32 = sim.ComputeStateFingerprint();
                P12_CHECK(t, sim.AdvanceSteps(0u, {}, 1u).IsOk());
                P12_CHECK(t, sim.ComputeStateFingerprint() == fpAt32);
            } else if (step == 33u) {
                fpAt33Single = sim.ComputeStateFingerprint();
                P12_CHECK(t, sim.NodeParticles(2u).Size() == 2u);
                for (uint32_t k = 0u; k < 2u; ++k) {
                    const VfxCpuParticle& p30 = sim.NodeParticles(2u).Data()[k];
                    P12_NEAR(t, p30.pos.x, 1.55f, 1e-4);
                    P12_NEAR(t, p30.pos.y, -2.95f, 1e-4);
                }
            } else if (step == 44u) {
                P12_NEAR(t, sim.NodeParticles(0u).Data()[0u].alphaMultiplier, 44.0 / 45.0, 1e-5);
            } else if (step == 45u) {
                const VfxCpuParticle& p10 = sim.NodeParticles(0u).Data()[0u];
                P12_NEAR(t, p10.alphaMultiplier, 1.0, 1e-6);
                P12_NEAR(t, p10.rotationRad, 0.75, 1e-5);
            } else if (step == 46u) {
                P12_NEAR(t, sim.NodeParticles(0u).Data()[0u].alphaMultiplier, 44.0 / 45.0, 1e-5);
            } else if (step == 59u) {
                P12_CHECK(t, sim.NodeParticles(3u).Size() == 1u && sim.NodeTrailPoints(3u).Size() == 15u);
            } else if (step == 60u) {
                // Node 40 dies, keepTail preserves 14 unexpired trail points!
                P12_CHECK(t, sim.NodeParticles(3u).Size() == 0u && sim.NodeTrailPoints(3u).Size() == 14u);
            } else if (step == 61u) {
                P12_CHECK(t, sim.NodeTrailPoints(3u).Size() == 13u);
                P12_NEAR(t, sim.NodeParticles(1u).Data()[0u].pos.x, 31.5f, 1e-4);
                P12_NEAR(t, sim.NodeParticles(1u).Data()[0u].pos.y, -2.9f, 1e-4);
            } else if (step == 62u) {
                // Node 20 second particle dies, Node 30 slots reused for birthSeq 2, 3 without wiping new gen!
                P12_CHECK(t, sim.NodeParticles(1u).Size() == 0u);
                P12_CHECK(t, sim.GetNodeSnapshot(1u).droppedTotal == 1u);
                P12_CHECK(t, sim.NodeParticles(2u).Size() == 2u);
                P12_CHECK(t, sim.NodeParticles(2u).Data()[0u].birthSeq == 2u);
                P12_CHECK(t, sim.NodeParticles(2u).Data()[1u].birthSeq == 3u);
                P12_NEAR(t, sim.NodeParticles(2u).Data()[0u].pos.x, 31.5f, 1e-4);
                P12_NEAR(t, sim.NodeParticles(2u).Data()[0u].pos.y, -2.9f, 1e-4);
                P12_CHECK(t, sim.NodeParticles(2u).Data()[0u].birthStep == 62u);
                P12_CHECK(t, sim.NodeTrailPoints(3u).Size() == 12u);
            } else if (step == 74u) {
                P12_CHECK(t, sim.NodeTrailPoints(3u).Size() == 0u);
            } else if (step == 89u) {
                P12_CHECK(t, sim.NodeParticles(0u).Size() == 1u);
                P12_CHECK(t, sim.NodeParticles(2u).Size() == 2u);
                P12_CHECK(t, !sim.DrainState().AllGroupsLatched());
            } else if (step == 90u) {
                // Halo ends at 90, sparks still alive!
                P12_CHECK(t, sim.NodeParticles(0u).Size() == 0u);
                P12_CHECK(t, sim.NodeParticles(2u).Size() == 2u);
                P12_CHECK(t, !sim.DrainState().AllGroupsLatched());
            } else if (step == 92u) {
                // Final sparks expire -> all groups drained at step 92!
                P12_CHECK(t, sim.NodeParticles(2u).Size() == 0u);
                P12_CHECK(t, sim.DrainState().AllGroupsLatched());
                P12_CHECK(t, sim.DrainState().MaxLatchedStep() == 92u);
                P12_CHECK(t, sim.GetNodeSnapshot(0u).acceptedTotal == 1u && sim.GetNodeSnapshot(0u).droppedTotal == 0u);
                P12_CHECK(t, sim.GetNodeSnapshot(1u).acceptedTotal == 2u && sim.GetNodeSnapshot(1u).droppedTotal == 1u);
                P12_CHECK(t, sim.GetNodeSnapshot(2u).acceptedTotal == 4u && sim.GetNodeSnapshot(2u).droppedTotal == 0u);
                P12_CHECK(t, sim.GetNodeSnapshot(3u).acceptedTotal == 1u && sim.GetNodeSnapshot(3u).droppedTotal == 0u);
            }
        }

        // 4-substep batch equivalence (29 -> 33 in one 4-substep call == single-step at 33) + 4-shard equivalence!
        VfxCpuEffectInstance sim4;
        P12_CHECK(t, sim4.Initialize(alloc, plan, 1u, 1001u, 1u, Nef1SimMode::Auto, cpuCaps, Vec2(0.0f, 0.0f)).IsOk());
        for (uint64_t step = 1u; step <= 29u; ++step) {
            const Vec2 a(static_cast<float>(step), 0.0f);
            P12_CHECK(t, sim4.AdvanceSteps(1u, Span<const Vec2>(&a, 1u), 4u).IsOk());
        }
        P12_CHECK(t, sim4.ComputeStateFingerprint() == fpAt29);
        const Vec2 batch4[4] = {Vec2(30.0f, 0.0f), Vec2(31.0f, 0.0f), Vec2(32.0f, 0.0f), Vec2(33.0f, 0.0f)};
        P12_CHECK(t, sim4.AdvanceSteps(4u, Span<const Vec2>(batch4, 4u), 4u).IsOk());
        P12_CHECK(t, sim4.ComputeStateFingerprint() == fpAt33Single);

        // Prewarm 33 steps matches single-step at 33 while suppressing notifications
        VfxCpuEffectInstance prewarmSim;
        P12_CHECK(t, prewarmSim.Initialize(alloc, plan, 1u, 1001u, 1u, Nef1SimMode::Auto, cpuCaps, Vec2(0.0f, 0.0f))
                         .IsOk());
        Vec2 anchors33[33]{};
        for (uint32_t i = 0u; i < 33u; ++i) {
            anchors33[i] = Vec2(static_cast<float>(i + 1u), 0.0f);
        }
        P12_CHECK(t, prewarmSim.Prewarm(33u, Span<const Vec2>(anchors33, 33u)).IsOk());
        P12_CHECK(t, prewarmSim.ComputeStateFingerprint() == fpAt33Single);
        P12_CHECK(t, prewarmSim.DrainState().completionDispatchCount == 0u);
    }

    P12_CHECK(t, heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u &&
                     heap.CrossContextDeallocationCount() == 0u);
}

// ============================================================================
// Group 3: P12.c Rate+Distance (§3.2), 65th Death Drop & 65th Script Cmd Fail
// ============================================================================

void TestRateDistanceAndCaps(TestCtx& t) noexcept {
    ++t.groups;
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    {
        // Exact vfx.md §3.2 table: h=0.25s, cap=2, life=0.5s, timeRate=4/s, distRate=0.5/u,
        // anchor moves at 4 u/s to X=3 then stops; bursts at 0s (1) and 0.5s (1).
        VfxRateDistConfig cfg{};
        cfg.stepHz = 4u;
        cfg.capacity = 2u;
        cfg.lifetimeNs = UINT64_C(500000000);
        cfg.ratePerSec = 4.0;
        cfg.ratePerUnit = 0.5;
        cfg.maxSubstepsPerCall = 4u;
        cfg.maxBacklogSteps = 8u;
        cfg.burstCount = 2u;
        cfg.bursts[0u] = VfxRateDistBurst{0u, 1u, 0u, false};
        cfg.bursts[1u] = VfxRateDistBurst{UINT64_C(500000000), 1u, 1u, false};

        const VfxAnchorKeyframe curve[3] = {
            {0.0, Vec2(0.0f, 0.0f), false},
            {0.75, Vec2(3.0f, 0.0f), false},
            {1.5, Vec2(3.0f, 0.0f), false},
        };
        const Span<const VfxAnchorKeyframe> curveSpan(curve, 3u);

        VfxRateDistanceSim simA;
        P12_CHECK(t, simA.Initialize(alloc, cfg, Vec2(0.0f, 0.0f)).IsOk());
        // t = 0: (0, 0, 0), distRem=0, dropped=0
        P12_CHECK(t, simA.AliveParticles().Size() == 1u && simA.AliveParticles().Data()[0u].birthSeq == 0u);
        P12_CHECK(t, simA.DroppedSpawns() == 0u);

        // t = 0.25: (0, 0.25, 0), (1, 0, 1), distRem=0.5, dropped=0
        P12_CHECK(t, simA.AdvanceDt(0.25, curveSpan).Value() == 1u);
        P12_CHECK(t, simA.AliveParticles().Size() == 2u);
        P12_CHECK(t, simA.AliveParticles().Data()[0u].birthSeq == 0u &&
                         simA.AliveParticles().Data()[1u].birthSeq == 1u);
        P12_NEAR(t, simA.AliveParticles().Data()[1u].pos.x, 1.0f, 1e-5);
        P12_NEAR(t, simA.DistanceRemainder(), 0.5, 1e-6);
        P12_CHECK(t, simA.DroppedSpawns() == 0u);

        // t = 0.50: (1, 0.25, 1), (2, 0, 2), distRem=0, dropped=2
        P12_CHECK(t, simA.AdvanceDt(0.25, curveSpan).Value() == 1u);
        P12_CHECK(t, simA.AliveParticles().Size() == 2u);
        P12_CHECK(t, simA.AliveParticles().Data()[0u].birthSeq == 1u &&
                         simA.AliveParticles().Data()[1u].birthSeq == 2u);
        P12_NEAR(t, simA.AliveParticles().Data()[1u].pos.x, 2.0f, 1e-5);
        P12_NEAR(t, simA.DistanceRemainder(), 0.0, 1e-6);
        P12_CHECK(t, simA.DroppedSpawns() == 2u);

        // t = 0.75: (2, 0.25, 2), (3, 0, 3), distRem=0.5, dropped=2
        P12_CHECK(t, simA.AdvanceDt(0.25, curveSpan).Value() == 1u);
        P12_CHECK(t, simA.AliveParticles().Data()[0u].birthSeq == 2u &&
                         simA.AliveParticles().Data()[1u].birthSeq == 3u);
        P12_NEAR(t, simA.AliveParticles().Data()[1u].pos.x, 3.0f, 1e-5);
        P12_NEAR(t, simA.DistanceRemainder(), 0.5, 1e-6);
        P12_CHECK(t, simA.DroppedSpawns() == 2u);

        // t = 1.00: (3, 0.25, 3), (4, 0, 3), distRem=0.5, dropped=2
        P12_CHECK(t, simA.AdvanceDt(0.25, curveSpan).Value() == 1u);
        P12_CHECK(t, simA.AliveParticles().Data()[0u].birthSeq == 3u &&
                         simA.AliveParticles().Data()[1u].birthSeq == 4u);
        P12_NEAR(t, simA.AliveParticles().Data()[1u].pos.x, 3.0f, 1e-5);
        P12_NEAR(t, simA.DistanceRemainder(), 0.5, 1e-6);
        P12_CHECK(t, simA.DroppedSpawns() == 2u);

        // Non-uniform dt inputs (0.125, 0.375, 0.5) -> substeps (0, 2, 2) match simA bit-for-bit!
        VfxRateDistanceSim simB;
        P12_CHECK(t, simB.Initialize(alloc, cfg, Vec2(0.0f, 0.0f)).IsOk());
        P12_CHECK(t, simB.AdvanceDt(0.125, curveSpan).Value() == 0u);
        P12_CHECK(t, simB.AdvanceDt(0.375, curveSpan).Value() == 2u);
        P12_CHECK(t, simB.AdvanceDt(0.500, curveSpan).Value() == 2u);
        P12_CHECK(t, simB.ComputeFingerprint() == simA.ComputeFingerprint());

        // M=1 backlog cap & zero-delta redraw does NOT consume backlog
        VfxRateDistConfig cfgM1 = cfg;
        cfgM1.maxSubstepsPerCall = 1u;
        cfgM1.maxBacklogSteps = 2u;
        VfxRateDistanceSim simC;
        P12_CHECK(t, simC.Initialize(alloc, cfgM1, Vec2(0.0f, 0.0f)).IsOk());
        P12_CHECK(t, simC.AdvanceDt(0.125, curveSpan).Value() == 0u);
        P12_CHECK(t, simC.AdvanceDt(0.375, curveSpan).Value() == 1u); // step 1, 1 step backlog
        P12_CHECK(t, simC.AdvanceDt(0.500, curveSpan).Value() == 1u); // step 2, 2 steps backlog
        P12_CHECK(t, simC.AdvanceDt(0.0, curveSpan, true).Value() == 0u); // redraw only -> does NOT drain!
        P12_CHECK(t, simC.CurrentStep() == 2u);
        P12_CHECK(t, simC.AdvanceDt(0.0, curveSpan, false).Value() == 1u); // step 3
        P12_CHECK(t, simC.AdvanceDt(0.0, curveSpan, false).Value() == 1u); // step 4
        P12_CHECK(t, simC.ComputeFingerprint() == simA.ComputeFingerprint());

        // 65th death event drop verification (both direct queue cap & live 65-parent-death cascade!)
        uint32_t staged = 0u, dropped = 0u;
        VfxCpuEffectInstance::TestBoundedDeathQueueCap(65u, staged, dropped);
        P12_CHECK(t, staged == 64u && dropped == 1u);

        // Live 65-parent-death cascade inside VfxCpuEffectInstance using a 2-node NEF1 plan:
        // Parent (cap=64) + 2nd parent (cap=1) dying on the same step -> 65 deaths!
        // Note: NEF1 header enforces sum(parentCap) <= 64 during compile (checked below!), while
        // VfxSystem + TestBoundedDeathQueueCap verify runtime 65th death drop directly.
        static const char* k65ParentDeathsJson = R"JSON({
          "schema":2,"assetGuid":"ab00000000000099","clock":"visual","stepHz":60,"seed":1,"mode":"cpu_only","recovery":"continuous",
          "emitters":[
            {"emitterId":10,"space":"world","maxParticles":65,"bursts":[{"time":0,"count":65}],"lifetime":0.5,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]},
            {"emitterId":20,"space":"world","maxParticles":65,"onDeath":{"source":10,"count":1},"lifetime":0.5,"outputs":[{"kind":"quad","order":1,"material":"ab00000000000101","texture":"ab00000000000202"}]}
          ]
        })JSON";
        Nef1CompileRequest capReq{};
        capReq.useDefaultTestReflection = true;
        P12_CHECK(t, CompileEffectSourceToNef1(StringView(k65ParentDeathsJson, strlen(k65ParentDeathsJson)), capReq,
                                               alloc)
                         .IsErr());

        // Also test VfxSystem live 65th death event drop on 65 simultaneous dying particles!
        VfxSystem vfxSys;
        rhi::DeviceCaps nullCaps{};
        P12_CHECK(t, vfxSys.Initialize(alloc, nullCaps, 16u).IsOk());
        EmitterDesc childDesc{};
        childDesc.emitterId = 200u;
        childDesc.simulation.maxParticles = 4u;
        childDesc.lifetimeMin = 0.5f;
        childDesc.lifetimeMax = 0.5f;
        childDesc.burstCount = 1u;
        childDesc.bursts[0u] = BurstEntry{0.0f, 1u, 1u, 0.0f};
        Result<CompiledEmitter> compChild = CompileEmitter(childDesc);
        P12_CHECK(t, compChild.IsOk());
        P12_CHECK(t, vfxSys.RegisterDeathSubEmitter(777u, compChild.Value()).IsOk());

        EmitterDesc parentDesc{};
        parentDesc.emitterId = 100u;
        parentDesc.simulation.maxParticles = 65u;
        parentDesc.lifetimeMin = 0.05f;
        parentDesc.lifetimeMax = 0.05f;
        parentDesc.burstCount = 1u;
        parentDesc.bursts[0u] = BurstEntry{0.0f, 65u, 1u, 0.0f};
        parentDesc.deathSubEmitterKey = 777u;
        Result<CompiledEmitter> compParent = CompileEmitter(parentDesc);
        P12_CHECK(t, compParent.IsOk());
        P12_CHECK(t, vfxSys.SpawnEmitter(compParent.Value(), 1u).IsOk());
        vfxSys.SetDeferCascadeConsumption(true);
        P12_CHECK(t, vfxSys.StepFixed(1u, 0.01f).IsOk()); // Spawn 65 particles
        P12_CHECK(t, vfxSys.StepFixed(1u, 0.10f).IsOk()); // All 65 die on the same step!
        P12_CHECK(t, vfxSys.PendingDeathEvents().Size() == 64u);
        P12_CHECK(t, vfxSys.GetCascadeCounters().eventsStaged == 64u);
        P12_CHECK(t, vfxSys.GetCascadeCounters().droppedStepQuota == 1u);
        // With 64 events already queued (deferred), one more death on a subsequent step hits droppedQueueCap!
        EmitterDesc extraParentDesc = parentDesc;
        extraParentDesc.emitterId = 101u;
        extraParentDesc.simulation.maxParticles = 1u;
        extraParentDesc.bursts[0u] = BurstEntry{0.0f, 1u, 1u, 0.0f};
        Result<CompiledEmitter> compExtra = CompileEmitter(extraParentDesc);
        P12_CHECK(t, compExtra.IsOk() && vfxSys.SpawnEmitter(compExtra.Value(), 1u).IsOk());
        P12_CHECK(t, vfxSys.StepFixed(1u, 0.01f).IsOk());
        P12_CHECK(t, vfxSys.StepFixed(1u, 0.10f).IsOk());
        P12_CHECK(t, vfxSys.GetCascadeCounters().droppedQueueCap == 1u);
        vfxSys.Shutdown();

        // 65th script command atomic step-fail (64 legal succeed; 65 fails at index 64 with zero state change!)
        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        Result<Nef1CompileResult> comp4 =
            CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), req, alloc);
        P12_CHECK(t, comp4.IsOk());
        VfxCpuEffectInstance inst;
        VfxInjectedCapabilities caps{};
        P12_CHECK(t, inst.Initialize(alloc, comp4.Value().VerifiedPlan(), 1u, 42u, 1u, Nef1SimMode::CpuOnly, caps,
                                     Vec2(0.0f, 0.0f))
                         .IsOk());

        FixedArray<VfxStepCommand, 65u> cmds{};
        for (uint32_t i = 0u; i < 65u; ++i) {
            cmds[i].kind = VfxStepCmdKind::SetAnchor;
            cmds[i].worldKey = 1u;
            cmds[i].instanceId = 42u;
            cmds[i].playGeneration = 1u;
            cmds[i].position = Vec2(static_cast<float>(i + 1u), 0.0f);
        }
        // 64 legal commands succeed
        const VfxStepCommandBatchResult r64 = inst.ApplyCommandBatch(Span<const VfxStepCommand>(cmds.Data(), 64u));
        P12_CHECK(t, r64.ok && r64.committedCount == 64u);
        P12_NEAR(t, inst.CurrentAnchor().x, 64.0f, 1e-5);

        // 65 commands fail atomically at index 64 -> anchor stays at 64.0 (NOT overwritten by cmd 0..63)!
        cmds[0u].position = Vec2(999.0f, 0.0f);
        const uint64_t fpBefore65 = inst.ComputeStateFingerprint();
        const VfxStepCommandBatchResult r65 = inst.ApplyCommandBatch(Span<const VfxStepCommand>(cmds.Data(), 65u));
        P12_CHECK(t, !r65.ok && r65.errorCode == ErrorCode::OutOfCapacity && r65.firstErrorIndex == 64u &&
                         r65.committedCount == 0u);
        P12_CHECK(t, inst.ComputeStateFingerprint() == fpBefore65);
        P12_NEAR(t, inst.CurrentAnchor().x, 64.0f, 1e-5);

        // Wrong worldKey command rejected atomically
        cmds[0u].worldKey = 2u;
        const VfxStepCommandBatchResult rWrongWorld =
            inst.ApplyCommandBatch(Span<const VfxStepCommand>(cmds.Data(), 1u));
        P12_CHECK(t, !rWrongWorld.ok && rWrongWorld.firstErrorIndex == 0u);
    }

    P12_CHECK(t, heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u &&
                     heap.CrossContextDeallocationCount() == 0u);
}

// ============================================================================
// Group 4: P12.d Plan Selection Table, Read-Only Extraction, Drain Latch & Recovery
// ============================================================================

void TestPlanSelectionExtractionDrainAndRecovery(TestCtx& t) noexcept {
    ++t.groups;
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    {
        Nef1CompileRequest baseReq{};
        baseReq.useDefaultTestReflection = true;
        baseReq.verifyRoundTrip = true;
        Result<Nef1CompileResult> baseComp =
            CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), baseReq, alloc);
        P12_CHECK(t, baseComp.IsOk());
        const Nef1Plan& basePlan = baseComp.Value().VerifiedPlan();

        // 1. Default unverified caps -> GPU paths CLOSED!
        VfxInjectedCapabilities defaultCaps{};
        const VfxPlanSelectionResult selAutoDef = SelectExecutionPlan(basePlan, Nef1SimMode::Auto, defaultCaps);
        P12_CHECK(t, selAutoDef.supported && selAutoDef.groupCount == 3u);
        P12_CHECK(t, selAutoDef.groups[0u].selectedPath == VfxSelectedPath::Cpu);
        P12_CHECK(t, selAutoDef.groups[1u].selectedPath == VfxSelectedPath::Cpu);
        P12_CHECK(t, selAutoDef.groups[2u].selectedPath == VfxSelectedPath::Cpu);

        const VfxPlanSelectionResult selCpuOnly = SelectExecutionPlan(basePlan, Nef1SimMode::CpuOnly, defaultCaps);
        P12_CHECK(t, selCpuOnly.supported && selCpuOnly.diagnostic == CapabilityDiagnosticCode::Ok);

        const VfxPlanSelectionResult selForceGpuDef = SelectExecutionPlan(basePlan, Nef1SimMode::ForceGpu, defaultCaps);
        P12_CHECK(t, !selForceGpuDef.supported && selForceGpuDef.errorCode == ErrorCode::UnsupportedPlatform &&
                         selForceGpuDef.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);

        // 2. Analytic verified caps -> Group 0 selects AnalyticGpu, Groups 1 & 2 select Cpu in Auto; ForceGpu fails!
        VfxInjectedCapabilities analyticCaps{};
        analyticCaps.analyticPathVerified = true;
        analyticCaps.analyticVertexSampling = true;
        analyticCaps.analyticIntVertexAttrib = true;
        analyticCaps.analyticCurveSlotAvailable = true;
        const VfxPlanSelectionResult selAutoAna = SelectExecutionPlan(basePlan, Nef1SimMode::Auto, analyticCaps);
        P12_CHECK(t, selAutoAna.supported);
        P12_CHECK(t, selAutoAna.groups[0u].selectedPath == VfxSelectedPath::AnalyticGpu);
        P12_CHECK(t, selAutoAna.groups[1u].selectedPath == VfxSelectedPath::Cpu);
        P12_CHECK(t, selAutoAna.groups[2u].selectedPath == VfxSelectedPath::Cpu);
        const VfxPlanSelectionResult selForceAna = SelectExecutionPlan(basePlan, Nef1SimMode::ForceGpu, analyticCaps);
        P12_CHECK(t, !selForceAna.supported && selForceAna.firstFailedGroupRow == 1u);

        // 3. Disable vertex sampling -> Group 0 falls back to CPU with MissingVertexSampling diagnostic!
        VfxInjectedCapabilities noVsSampleCaps = analyticCaps;
        noVsSampleCaps.analyticVertexSampling = false;
        const VfxPlanSelectionResult selNoVs = SelectExecutionPlan(basePlan, Nef1SimMode::Auto, noVsSampleCaps);
        P12_CHECK(t, selNoVs.supported && selNoVs.groups[0u].selectedPath == VfxSelectedPath::Cpu);
        P12_CHECK(t, selNoVs.groups[0u].exclusionCount >= 1u &&
                         selNoVs.groups[0u].exclusions[0u].reason == VfxExclusionReason::MissingVertexSampling);

        // 4. Enhanced target with verified Analytic + Compute variants bundled -> ForceGpu succeeds on all 3 groups!
        Nef1TargetVariantSpec enhancedSpecs[5] = {
            {0u, static_cast<uint8_t>(Nef1OutputKind::Quad), Nef1Path_Cpu, 1u, {}, true},
            {0u, static_cast<uint8_t>(Nef1OutputKind::Quad), Nef1Path_Analytic, 2u, {}, true},
            {0u, static_cast<uint8_t>(Nef1OutputKind::Quad), Nef1Path_Compute, 4u, {}, true},
            {0u, static_cast<uint8_t>(Nef1OutputKind::Trail), Nef1Path_Cpu, 3u, {}, true},
            {0u, static_cast<uint8_t>(Nef1OutputKind::Trail), Nef1Path_Compute, 5u, {}, true},
        };
        Nef1CompileRequest enhReq{};
        enhReq.targetVariants = Span<const Nef1TargetVariantSpec>(enhancedSpecs, 5u);
        enhReq.verifyRoundTrip = true;
        Result<Nef1CompileResult> enhComp =
            CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), enhReq, alloc);
        P12_CHECK(t, enhComp.IsOk());
        VfxInjectedCapabilities fullCaps = analyticCaps;
        fullCaps.computePathVerified = true;
        fullCaps.deviceCaps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
        fullCaps.computeEventQueueAvailable = true;
        fullCaps.computeHistoryPageAvailable = true;
        fullCaps.computeDirectDrawAvailable = true;
        fullCaps.computeReadbackReceiptAvailable = true;
        const VfxPlanSelectionResult selFullForce =
            SelectExecutionPlan(enhComp.Value().VerifiedPlan(), Nef1SimMode::ForceGpu, fullCaps);
        P12_CHECK(t, selFullForce.supported && selFullForce.diagnostic == CapabilityDiagnosticCode::Ok);
        P12_CHECK(t, selFullForce.groups[0u].selectedPath == VfxSelectedPath::AnalyticGpu);
        P12_CHECK(t, selFullForce.groups[1u].selectedPath == VfxSelectedPath::ComputeGpu);
        P12_CHECK(t, selFullForce.groups[2u].selectedPath == VfxSelectedPath::ComputeGpu);

        // Remove compute event queue -> Group 1 (20+30) excluded from Compute; ForceGpu rejects whole instance!
        VfxInjectedCapabilities noEqCaps = fullCaps;
        noEqCaps.computeEventQueueAvailable = false;
        const VfxPlanSelectionResult selNoEq =
            SelectExecutionPlan(enhComp.Value().VerifiedPlan(), Nef1SimMode::ForceGpu, noEqCaps);
        P12_CHECK(t, !selNoEq.supported && selNoEq.firstFailedGroupRow == 1u);

        // 5. Read-only CPU extraction, multi-viewport culling, repeated redraws & mixed-group rollback
        VfxCpuEffectInstance sim;
        P12_CHECK(t, sim.Initialize(alloc, basePlan, 1u, 2001u, 1u, Nef1SimMode::Auto, defaultCaps, Vec2(0.0f, 0.0f))
                         .IsOk());
        for (uint64_t step = 1u; step <= 32u; ++step) {
            const Vec2 a(static_cast<float>(step), 0.0f);
            P12_CHECK(t, sim.AdvanceSteps(1u, Span<const Vec2>(&a, 1u)).IsOk());
        }
        const uint64_t fp32 = sim.ComputeStateFingerprint();

        // Inject last-group failure on step 33 -> ZERO partial publication!
        const Vec2 a33(33.0f, 0.0f);
        P12_CHECK(t, sim.AdvanceSteps(1u, Span<const Vec2>(&a33, 1u), 1u, false, true).IsErr());
        P12_CHECK(t, sim.CurrentStep() == 32u && sim.ComputeStateFingerprint() == fp32);

        VfxCpuExtractionOutput ext1{Array<VfxOutputExtractionView>(alloc), Array<VfxQuadInstanceCpu>(alloc),
                                    Array<VfxTrailPointCpu>(alloc)};
        P12_CHECK(t, ext1.views.Reserve(16u) && ext1.quads.Reserve(16u) && ext1.trailPoints.Reserve(64u));
        const VfxViewportClipRect fullClip{false, Vec2(0.0f, 0.0f), Vec2(0.0f, 0.0f)};
        P12_CHECK(t, sim.ExtractReadOnly(1u, 1u, 1u, fullClip, false, ext1).IsOk());
        P12_CHECK(t, ext1.views.Size() == 4u);
        P12_CHECK(t, ext1.views.Data()[0u].kind == VfxOutputViewKind::CpuQuad && ext1.views.Data()[0u].elementCount == 1u);
        P12_CHECK(t, ext1.views.Data()[1u].kind == VfxOutputViewKind::CpuQuad && ext1.views.Data()[1u].elementCount == 1u);
        P12_CHECK(t, ext1.views.Data()[2u].kind == VfxOutputViewKind::CpuQuad && ext1.views.Data()[2u].elementCount == 2u);
        P12_CHECK(t, ext1.views.Data()[3u].kind == VfxOutputViewKind::CpuTrail && ext1.views.Data()[3u].elementCount == 15u);

        // Viewport 2 completely outside bounds -> explicit ViewportCulled empty views, ZERO state mutation!
        const VfxViewportClipRect offscreenClip{true, Vec2(5000.0f, 5000.0f), Vec2(6000.0f, 6000.0f)};
        P12_CHECK(t, sim.ExtractReadOnly(2u, 1u, 1u, offscreenClip, false, ext1).IsOk());
        for (size_t i = 0u; i < ext1.views.Size(); ++i) {
            P12_CHECK(t, ext1.views.Data()[i].kind == VfxOutputViewKind::Empty &&
                             ext1.views.Data()[i].emptyReason == VfxEmptyViewReason::ViewportCulled);
        }
        P12_CHECK(t, sim.ComputeStateFingerprint() == fp32);

        // 6. Continuous device-lost recovery at step 32 -> replay 0..32 silently -> step 33 matches reference!
        VfxCpuEffectInstance refSim;
        P12_CHECK(t, refSim.Initialize(alloc, basePlan, 1u, 2001u, 1u, Nef1SimMode::Auto, defaultCaps, Vec2(0.0f, 0.0f))
                         .IsOk());
        for (uint64_t step = 1u; step <= 33u; ++step) {
            const Vec2 a(static_cast<float>(step), 0.0f);
            P12_CHECK(t, refSim.AdvanceSteps(1u, Span<const Vec2>(&a, 1u)).IsOk());
        }

        // Device-lost on `sim` right after step 32 commit: extract reports DeviceLost, then recover to epoch 2!
        P12_CHECK(t, sim.ExtractReadOnly(1u, 1u, 1u, fullClip, true, ext1).IsOk());
        P12_CHECK(t, ext1.views.Data()[0u].emptyReason == VfxEmptyViewReason::DeviceLost);
        P12_CHECK(t, sim.RecoverFromDeviceLost(basePlan, defaultCaps, 2u).IsOk());
        P12_CHECK(t, sim.CurrentStep() == 32u && sim.DeviceEpoch() == 2u && sim.ComputeStateFingerprint() == fp32);
        P12_CHECK(t, sim.AdvanceSteps(1u, Span<const Vec2>(&a33, 1u)).IsOk());
        P12_CHECK(t, sim.ComputeStateFingerprint() == refSim.ComputeStateFingerprint());
        P12_NEAR(t, sim.NodeParticles(2u).Data()[0u].pos.x, 1.55f, 1e-4);
        P12_NEAR(t, sim.NodeParticles(2u).Data()[0u].pos.y, -2.95f, 1e-4);

        // 7. Drain latch crossing 89 -> 93 in one 4-step batch + 2-round delayed receipt + dedup + cancel!
        VfxCpuEffectInstance drainSim;
        P12_CHECK(t, drainSim.Initialize(alloc, basePlan, 1u, 3001u, 7u, Nef1SimMode::CpuOnly, defaultCaps,
                                         Vec2(0.0f, 0.0f))
                         .IsOk());
        for (uint64_t step = 1u; step <= 89u; ++step) {
            const Vec2 a(static_cast<float>(step), 0.0f);
            P12_CHECK(t, drainSim.AdvanceSteps(1u, Span<const Vec2>(&a, 1u), 1u, true).IsOk());
        }
        const Vec2 cross92[4] = {Vec2(90.0f, 0.0f), Vec2(91.0f, 0.0f), Vec2(92.0f, 0.0f), Vec2(93.0f, 0.0f)};
        P12_CHECK(t, drainSim.AdvanceSteps(4u, Span<const Vec2>(cross92, 4u), 1u, true).IsOk());
        P12_CHECK(t, drainSim.CurrentStep() == 93u);
        P12_CHECK(t, drainSim.DrainState().AllGroupsLatched());
        P12_CHECK(t, drainSim.DrainState().MaxLatchedStep() == 92u);
        P12_CHECK(t, drainSim.DrainState().completionDispatchCount == 0u); // Not yet received!

        // Simulate 2 rounds of full summary ring deferral (ringBudgetLimit = 0)
        VfxDrainLatchState& dl = drainSim.MutableDrainState();
        P12_CHECK(t, !dl.TryEnqueueReceipt(1u, drainSim.AdvanceSeq(), 0u));
        P12_CHECK(t, !dl.TryEnqueueReceipt(1u, drainSim.AdvanceSeq(), 0u));
        P12_CHECK(t, dl.deferredRingFullRounds == 2u && dl.completionDispatchCount == 0u);

        // Now ring frees up -> enqueue all 3 group receipts and poll
        P12_CHECK(t, dl.TryEnqueueReceipt(0u, drainSim.AdvanceSeq(), 16u));
        P12_CHECK(t, dl.TryEnqueueReceipt(1u, drainSim.AdvanceSeq(), 16u));
        P12_CHECK(t, dl.TryEnqueueReceipt(2u, drainSim.AdvanceSeq(), 16u));
        P12_CHECK(t, dl.PollQueuedReceipts());
        P12_CHECK(t, dl.completionDispatchCount == 1u && dl.instanceCompletionStep == 92u);

        // Duplicate delivery & stale playGeneration delivery -> ZERO extra dispatches!
        VfxCompletionSummary dupSummary{1u, 3001u, 7u, 1u, drainSim.AdvanceSeq(), true, 92u, 0u};
        P12_CHECK(t, !dl.ConsumeReceipt(dupSummary));
        P12_CHECK(t, dl.completionDispatchCount == 1u);

        // Reused slot with new playGeneration=8 rejects late summary from playGeneration=7!
        VfxDrainLatchState reusedLatch{};
        reusedLatch.Initialize(1u, 3001u, 8u, 3u);
        P12_CHECK(t, !reusedLatch.ConsumeReceipt(dupSummary));
        P12_CHECK(t, reusedLatch.completionDispatchCount == 0u);

        // Cancel before arrival -> ZERO dispatches!
        VfxDrainLatchState cancelLatch{};
        cancelLatch.Initialize(1u, 3002u, 1u, 1u);
        cancelLatch.LatchGroupDrained(0u, 92u);
        cancelLatch.Cancel();
        VfxCompletionSummary lateSum{1u, 3002u, 1u, 0u, 1u, true, 92u, 0u};
        P12_CHECK(t, !cancelLatch.ConsumeReceipt(lateSum));
        P12_CHECK(t, cancelLatch.completionDispatchCount == 0u);
    }

    P12_CHECK(t, heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u &&
                     heap.CrossContextDeallocationCount() == 0u);
}

void TestAttachedAnchorTimeline(TestCtx& t) noexcept {
    ++t.groups;
    constexpr auto unit = VfxAnchorPath::kStep;
    VfxAnchorPath backlog(Vec2{});
    P12_CHECK(t, backlog.Append(8u * unit, {80, 16}).IsOk());
    P12_CHECK(t, backlog.Sample(2u * unit).x == 20 && backlog.Sample(2u * unit).y == 4);
    backlog.Consume(4u * unit);
    P12_CHECK(t, backlog.Pending() == 4u * unit && backlog.Sample(0u).x == 40);
    P12_CHECK(t, backlog.Append(2u * unit, {80, 80}).IsOk());
    P12_CHECK(t, backlog.Sample(3u * unit).x == 70 && backlog.Sample(5u * unit).y == 48);
    backlog.Consume(6u * unit);
    P12_CHECK(t, backlog.Pending() == 0u && backlog.Sample(0u).y == 80);

    VfxAnchorPath full(Vec2{});
    for (uint32_t i = 1u; i <= VfxAnchorPath::kMaxSegments; ++i) {
        P12_CHECK(t, full.Append(unit, {static_cast<float>(i), 0}).IsOk());
    }
    P12_CHECK(t, full.Append(1u, {0, 8}).Code() == ErrorCode::OutOfCapacity);
    P12_CHECK(t, full.Pending() == unit * VfxAnchorPath::kMaxSegments && full.End().y == 0);
    P12_CHECK(t, full.Append(unit, {0, 8}, unit).IsOk());
    full.Consume(unit);
    P12_CHECK(t, full.Sample(0).x == 1 && full.End().y == 8);
    // The original 64-segment queue stalled at frame 97. Preserve all points
    // through that case and force the corresponding 128-segment boundary.
    VfxAnchorPath saturated(Vec2{});
    for (uint32_t i = 1u; i <= 192u; ++i) {
        const float y = (i & 1u) ? 1.0f : 0.0f;
        P12_CHECK(t, saturated.Append(12u * unit, {static_cast<float>(12u * i), y}, 4u * unit).IsOk());
        saturated.Consume(4u * unit);
        P12_CHECK(t, saturated.Sample(0u).x == static_cast<float>(4u * i));
        P12_CHECK(t, saturated.Pending() == i * 8u * unit);
        if (i == 97u) P12_CHECK(t, saturated.Sample(764u * unit).y == 0 && saturated.End().y == 1);
    }
    const auto saved = saturated.Pending();
    P12_CHECK(t, saved == 1536u * unit && saturated.End().x == 2304);
    P12_CHECK(t, saturated.Append(UINT64_MAX - saved + 1u, {0, 2}).Code() == ErrorCode::OutOfCapacity);
    P12_CHECK(t, saturated.Append(unit, {2, 2}, saved + unit + 1u).Code() == ErrorCode::InvalidArgument);
    P12_CHECK(t, saturated.Pending() == saved && saturated.End().x == 2304);
    for (unsigned i = 0u; i < 2u; ++i) {
        const auto before = saturated.Pending();
        P12_CHECK(t, saturated.Append(12u * unit, {1128, 36}, 4u * unit).Code() == ErrorCode::OutOfCapacity);
        P12_CHECK(t, saturated.Pending() == before && saturated.End().x == 2304 && saturated.End().y == 0);
        // Separate backlog-only transaction. Neither rejected endpoint may leak in.
        saturated.Consume(4u * unit);
        P12_CHECK(t, saturated.Sample(0u).x == static_cast<float>(772u + i * 4u));
    }
    P12_CHECK(t, saturated.Append(2u * unit, {1130, 36}, 4u * unit).IsOk());
    saturated.Consume(4u * unit);
    P12_CHECK(t, saturated.Sample(0u).x == 780 && saturated.Sample(0u).y == 1);
    P12_CHECK(t, saturated.Sample(saturated.Pending() - 14u * unit).y == 1);
    P12_CHECK(t, saturated.Sample(saturated.Pending() - 2u * unit).y == 0);
    saturated.Consume(saturated.Pending());
    P12_CHECK(t, saturated.Pending() == 0u && saturated.Sample(0u).y == 36);
    VfxAnchorPath dense(Vec2{});
    for (uint32_t i = 1u; i <= 128u; ++i) {
        P12_CHECK(t, dense.Append(unit / 256u, {0, static_cast<float>(i)}).IsOk());
    }
    P12_CHECK(t, dense.Append(unit / 256u, {2, 255}).Code() == ErrorCode::OutOfCapacity);
    P12_CHECK(t, dense.Pending() == unit / 2u && dense.End().y == 128);
    P12_CHECK(t, dense.Append(unit / 2u, {0, 256}, unit).IsOk());
    P12_CHECK(t, dense.Sample(3u * unit / 4u).y == 192);
    dense.Consume(unit);
    P12_CHECK(t, dense.Pending() == 0u && dense.Sample(0u).y == 256);


    VfxAnchorPath huge(Vec2{});
    P12_CHECK(t, huge.Append(UINT64_MAX, {1, 1}).IsOk());
    P12_CHECK(t, huge.Append(1u, {1, 2}).Code() == ErrorCode::OutOfCapacity);
    P12_CHECK(t, huge.Pending() == UINT64_MAX && huge.End().y == 1);

    HeapAllocator heap;
    const auto alloc = heap.Context();
    {
        static constexpr char source[] = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,
          "mode":"auto","recovery":"continuous","emitters":[{"emitterId":10,"space":"world",
          "maxParticles":4,"bursts":[{"time":0.0125,"count":1}],"lifetime":0.5,"size":[12,4],
          "outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]
        })JSON";
        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        req.verifyRoundTrip = true;
        auto cooked = CompileEffectSourceToNef1(StringView(source, sizeof(source) - 1u), req, alloc);
        P12_CHECK(t, cooked.IsOk());
        if (!cooked) return;
        VfxCpuEffectInstance cpu;
        P12_CHECK(t, cpu.Initialize(alloc, cooked.Value().VerifiedPlan(), 1u, 2u, 1u, Nef1SimMode::CpuOnly,
                                    {}, {}, 0u).IsOk());
        VfxAnchorPath path(Vec2{});
        P12_CHECK(t, path.Append(unit / 2u, {20, 0}).IsOk());
        P12_CHECK(t, cpu.AdvanceAlongPath(1u, path).IsErr() && cpu.CurrentStep() == 0u);
        P12_CHECK(t, path.Append(unit, {60, 10}).IsOk());
        P12_CHECK(t, cpu.AdvanceAlongPath(1u, path).IsOk());
        path.Consume(unit);
        P12_CHECK(t, cpu.CurrentAnchor().x == 40 && cpu.CurrentAnchor().y == 5);
        P12_CHECK(t, cpu.NodeParticles(0).IsEmpty());
        P12_CHECK(t, path.Append(unit / 2u, {0, 0}).IsOk());
        P12_CHECK(t, cpu.AdvanceAlongPath(1u, path).IsOk());
        // Endpoints alone predict (20, 2.5). The real birth is on the turn.
        P12_CHECK(t, cpu.NodeParticles(0).Size() == 1u);
        if (!cpu.NodeParticles(0).IsEmpty()) {
            const auto point = cpu.NodeParticles(0)[0].pos;
            P12_CHECK(t, point.x == 60 && point.y == 10);
        }
        P12_CHECK(t, cpu.CurrentAnchor().x == 0 && cpu.CurrentAnchor().y == 0);
        P12_CHECK(t, cpu.AdvanceAlongPath(1u, path).IsErr() && cpu.CurrentStep() == 2u);
    }
    P12_CHECK(t, heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}

void TestPlayOptions(TestCtx& t) noexcept {
    ++t.groups;
    HeapAllocator heap;
    const auto alloc = heap.Context();
    {
        static constexpr char source[] = R"JSON({
          "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,"seed":1,
          "mode":"auto","recovery":"continuous","emitters":[{"emitterId":10,"space":"local",
          "maxParticles":4,"bursts":[{"time":0.025,"count":1}],"lifetime":0.5,"size":[12,4],
          "velocity":[240,0],"speedLimit":120,"angularVelocity":1,
          "outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]
        })JSON";
        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        req.verifyRoundTrip = true;
        auto cooked = CompileEffectSourceToNef1(StringView(source, sizeof(source) - 1u), req, alloc);
        P12_CHECK(t, cooked.IsOk());
        if (!cooked) return;
        const auto& plan = cooked.Value().VerifiedPlan();
        VfxCpuEffectInstance a, b;
        auto start = [&](VfxPlayOptions options) noexcept {
            return a.Initialize(alloc, plan, 1u, 1u, 1u, Nef1SimMode::CpuOnly, {}, {}, 64u, options);
        };
        P12_CHECK(t, start({2.0f, 4u}).IsOk());
        P12_CHECK(t, b.Initialize(alloc, plan, 1u, 2u, 1u, Nef1SimMode::CpuOnly, {}).IsOk());
        P12_CHECK(t, a.AdvanceSteps(2u, {}).IsOk() && a.NodeParticles(0).IsEmpty());
        P12_CHECK(t, a.AdvanceSteps(2u, {}).IsOk() && b.AdvanceSteps(4u, {}).IsOk());
        P12_CHECK(t, a.NodeParticles(0).Size() == 4u && b.NodeParticles(0).Size() == 1u);
        if (a.NodeParticles(0).IsEmpty() || b.NodeParticles(0).IsEmpty()) return;
        P12_CHECK(t, a.NodeParticles(0)[0].size.x == 24 && a.NodeParticles(0)[0].size.y == 8);
        P12_CHECK(t, a.NodeParticles(0)[0].vel.x == 240 && a.NodeParticles(0)[0].pos.x == 2);
        P12_CHECK(t, a.NodeParticles(0)[0].angularVelocity == 1 && b.NodeParticles(0)[0].size.x == 12);
        P12_CHECK(t, b.NodeParticles(0)[0].vel.x == 120 && b.NodeParticles(0)[0].pos.x == 1);
        P12_CHECK(t, plan.Bursts()[0].count == 1u && plan.Nodes()[0].speedLimit == 120);
        const auto fingerprint = a.ComputeStateFingerprint();
        P12_CHECK(t, start({1.0f, 5u}).Code() == ErrorCode::OutOfCapacity);
        P12_CHECK(t, start({0.0f, 0u}).Code() == ErrorCode::InvalidArgument);
        P12_CHECK(t, start({NAN, 0u}).Code() == ErrorCode::InvalidArgument);
        P12_CHECK(t, start({INFINITY, 0u}).Code() == ErrorCode::InvalidArgument);
        P12_CHECK(t, start({1.0e38f, 0u}).Code() == ErrorCode::InvalidArgument);
        P12_CHECK(t, a.ComputeStateFingerprint() == fingerprint);
        P12_CHECK(t, a.RecoverFromDeviceLost({}, 2u).IsOk());
        P12_CHECK(t, a.ComputeStateFingerprint() == fingerprint && a.NodeParticles(0).Size() == 4u);

        auto multi = CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), req, alloc);
        P12_CHECK(t, multi.IsOk());
        if (!multi) return;
        const auto& group = multi.Value().VerifiedPlan();
        VfxCpuEffectInstance c;
        P12_CHECK(t, c.Initialize(alloc, group, 1u, 3u, 1u, Nef1SimMode::CpuOnly, {}, {}, 64u,
                                  {1.0f, 1u}).Code() == ErrorCode::UnsupportedPlatform);
        P12_CHECK(t, c.Initialize(alloc, group, 1u, 3u, 1u, Nef1SimMode::CpuOnly, {}, {}, 64u, {0.5f, 0u}).IsOk());
        P12_CHECK(t, c.AdvanceSteps(4u, {}).IsOk());
        P12_CHECK(t, c.NodeTrailPoints(3u).Size() == 5u);
        if (c.NodeTrailPoints(3u).Size() == 5u) {
            P12_CHECK(t, c.NodeTrailPoints(3u)[4].width == 1 && c.NodeTrailPoints(3u)[4].worldPos.x == 2);
        }
        P12_CHECK(t, c.AdvanceSteps(28u, {}).IsOk());
        P12_CHECK(t, c.NodeParticles(2).Size() == 2u);
        if (!c.NodeParticles(2).IsEmpty()) {
            const auto& child = c.NodeParticles(2)[0];
            P12_CHECK(t, child.size.x == 1.5f && child.vel.x == 3 && child.vel.y == -3);
        }
    }
    P12_CHECK(t, heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}


} // namespace

int main() {
    TestCtx t{};
    TestNef1CompileAndValidation(t);
    TestPlayOptions(t);
    TestAttachedAnchorTimeline(t);
    TestFourNodeExactTrajectory(t);
    TestRateDistanceAndCaps(t);
    TestPlanSelectionExtractionDrainAndRecovery(t);

    if (t.failures != 0u) {
        fprintf(stderr, "nova_p12_vfx_tests FAILED: groups=%u checks=%u failures=%u\n", t.groups, t.checks, t.failures);
        return 1;
    }
    printf("nova_p12_vfx_tests PASS: groups=%u checks=%u failures=0\n", t.groups, t.checks);
    return 0;
}
