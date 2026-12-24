#include "ai_probe.hpp"
#include <stdio.h>
#include <string.h>
#include <type_traits>

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#error "purity_probe.cpp must be compiled without NOVA_SHIPPING"
#endif

namespace {

using namespace nova;
using namespace nova::probe;

static_assert(kAll == 255u);
static_assert(kMaxTicksPerRequest == 600u);
static_assert(kMaxFiles == 4u);
static_assert(kMaxBytes == 4096u);
static_assert(kMaxBuildIdLength == 63u);
static_assert(!std::is_copy_constructible_v<LocalProbe>);
static_assert(!std::is_copy_assignable_v<LocalProbe>);
static_assert(!IsHardwareGpuSource(CaptureSource::None));
static_assert(!IsHardwareGpuSource(CaptureSource::SoftwareOffscreen));
static_assert(IsHardwareGpuSource(CaptureSource::GpuVulkan));
static_assert(IsHardwareGpuSource(CaptureSource::GpuWebGL2));
static_assert(IsHardwareGpuSource(CaptureSource::GpuMetal));
static_assert(IsHardwareGpuSource(CaptureSource::GpuD3D12));
static_assert(IsHardwareGpuSource(CaptureSource::GpuGles3));

constexpr char kValidRule[] =
        "options gen2\n"
        "require nova_host\n"
        "[export]\n"
        "def hit(var host : HostState; delta : int) : int {\n"
        "    let score = read_field(host, 7) + delta * 2\n"
        "    write_field(host, 7, score)\n"
        "    return score\n"
        "}\n";

[[nodiscard]] bool VerifyPureValueHelpers() noexcept {
    if (CaptureSourceName(CaptureSource::None) != StringView("none") ||
        CaptureSourceName(CaptureSource::SoftwareOffscreen) != StringView("software_offscreen") ||
        CaptureSourceName(CaptureSource::GpuWebGL2) != StringView("gpu_webgl2")) {
        return false;
    }
    const ObservedField nullField = ObservedField::Null("n");
    const ObservedField intField = ObservedField::Int("score", 7);
    const ObservedField boolField = ObservedField::Bool("ok", true);
    return nullField.kind == ObservedValueKind::Null && intField.kind == ObservedValueKind::Int64 &&
           intField.intValue == 7 && boolField.kind == ObservedValueKind::Bool && boolField.boolValue;
}

[[nodiscard]] bool VerifyNegotiateBoundaries() noexcept {
    if (!VerifyPureValueHelpers()) {
        return false;
    }
    Config valid{};
    valid.sessionId = 9;
    valid.bundleDigest = 10;
    valid.buildId = StringView("purity-probe-v1");
    if (!Negotiate(valid).IsOk()) {
        return false;
    }

    Config shipping = valid;
    shipping.profile = BuildProfile::Shipping;
    if (Negotiate(shipping).IsOk() || Negotiate(shipping).GetError().code != ErrorCode::UnsupportedPlatform) {
        return false;
    }

    Config remote = valid;
    remote.local = false;
    if (Negotiate(remote).IsOk() || Negotiate(remote).GetError().code != ErrorCode::UnsupportedPlatform) {
        return false;
    }

    Config badVersion = valid;
    badVersion.protocolVersion = 2;
    if (Negotiate(badVersion).IsOk() || Negotiate(badVersion).GetError().code != ErrorCode::VersionMismatch) {
        return false;
    }

    Config missingSession = valid;
    missingSession.sessionId = 0;
    if (Negotiate(missingSession).IsOk() || Negotiate(missingSession).GetError().code != ErrorCode::InvalidArgument) {
        return false;
    }

    Config missingDigest = valid;
    missingDigest.bundleDigest = 0;
    if (Negotiate(missingDigest).IsOk() || Negotiate(missingDigest).GetError().code != ErrorCode::InvalidArgument) {
        return false;
    }

    Config emptyBuildId = valid;
    emptyBuildId.buildId = StringView("", 0);
    if (Negotiate(emptyBuildId).IsOk() || Negotiate(emptyBuildId).GetError().code != ErrorCode::InvalidArgument) {
        return false;
    }

    const char nulBytes[] = {'a', '\0', 'b'};
    Config nulBuildId = valid;
    nulBuildId.buildId = StringView(nulBytes, sizeof(nulBytes));
    if (Negotiate(nulBuildId).IsOk() || Negotiate(nulBuildId).GetError().code != ErrorCode::InvalidArgument) {
        return false;
    }

    Config newlineBuildId = valid;
    newlineBuildId.buildId = StringView("bad\nid");
    if (Negotiate(newlineBuildId).IsOk() || Negotiate(newlineBuildId).GetError().code != ErrorCode::InvalidArgument) {
        return false;
    }

    char overlong[kMaxBuildIdLength + 2];
    memset(overlong, 'x', kMaxBuildIdLength + 1);
    overlong[kMaxBuildIdLength + 1] = '\0';
    Config longBuildId = valid;
    longBuildId.buildId = StringView(overlong, kMaxBuildIdLength + 1);
    if (Negotiate(longBuildId).IsOk() || Negotiate(longBuildId).GetError().code != ErrorCode::InvalidArgument) {
        return false;
    }

    return true;
}

[[nodiscard]] bool VerifyProbeLifecycle(AllocatorContext alloc) noexcept {
    LocalProbe app;
    Config cfg{};
    cfg.sessionId = 9;
    cfg.bundleDigest = 10;
    cfg.buildId = StringView("purity-probe");

    const Result<Session> opened = app.Open(alloc, cfg, 42);
    if (!opened.IsOk()) {
        return false;
    }
    const Session& session = opened.Value();
    if (session.protocolVersion != 1 || session.buildProfile != BuildProfile::Development ||
        session.sessionId != 9 || session.bundleDigest != 10 || session.worldEpoch != 1 ||
        session.worldKey == 0 || session.currentTick != 0 || strcmp(session.buildId, "purity-probe") != 0) {
        return false;
    }

    const StepReport step1 = app.StepHeadless({9, 1, 1}, 1);
    if (!step1.ok || step1.startTick != 0 || step1.endTick != 1 || step1.stateHash == 0 ||
        step1.nanDetections != 0 || step1.scriptExceptions != 0 ||
        step1.capacityOverflows != 0 || step1.assertionFailures != 0) {
        return false;
    }

    // Replayed requestId, wrong sessionId, wrong worldEpoch, and out-of-range ticks must not mutate state.
    if (app.StepHeadless({9, 1, 1}, 1).ok || app.StepHeadless({10, 1, 2}, 1).ok ||
        app.StepHeadless({9, 2, 2}, 1).ok) {
        return false;
    }
    const StepReport zeroTicks = app.StepHeadless({9, 1, 2}, 0);
    const StepReport tooManyTicks = app.StepHeadless({9, 1, 3}, kMaxTicksPerRequest + 1);
    if (zeroTicks.ok || zeroTicks.error.code != ErrorCode::InvalidArgument || zeroTicks.endTick != 1 ||
        zeroTicks.stateHash != step1.stateHash ||
        tooManyTicks.ok || tooManyTicks.error.code != ErrorCode::InvalidArgument || tooManyTicks.endTick != 1 ||
        tooManyTicks.stateHash != step1.stateHash) {
        return false;
    }

    const Result<String> snap1 = app.InspectSceneJson({9, 1, 4});
    if (!snap1.IsOk() || snap1.Value().TryCStr() == nullptr || app.Info().currentTick != 1) {
        return false;
    }
    const char* jsonText = snap1.Value().TryCStr();
    if (strstr(jsonText, "\"sessionId\":\"9\"") == nullptr || strstr(jsonText, "\"tick\":\"1\"") == nullptr ||
        strstr(jsonText, "\"uiDom\":null") == nullptr || strstr(jsonText, "\"stateHash\":") == nullptr) {
        return false;
    }

    // CompileCheck negative (syntax + traversal path) and positive must preserve snapshot & leak nothing.
    const FileUpdate badScript{StringView("res://patch/game.das"), StringView("options gen2\nunsafe {}\n")};
    const CompileCheckReport badReport = app.CompileCheck({9, 1, 5}, Span<const FileUpdate>(&badScript, 1));
    if (badReport.ok || badReport.count != 1 || badReport.diagnostics[0].code != ErrorCode::CompileFailed) {
        return false;
    }
    const FileUpdate traversalFile{StringView("res://../escape.das"), StringView(kValidRule)};
    const CompileCheckReport traversalReport = app.CompileCheck({9, 1, 6}, Span<const FileUpdate>(&traversalFile, 1));
    if (traversalReport.ok || traversalReport.count == 0) {
        return false;
    }
    const FileUpdate goodScript{StringView("res://patch/game.das"), StringView(kValidRule)};
    const CompileCheckReport goodReport = app.CompileCheck({9, 1, 7}, Span<const FileUpdate>(&goodScript, 1));
    if (!goodReport.ok || goodReport.count != 0) {
        return false;
    }

    const Result<String> snapAfterCompile = app.InspectSceneJson({9, 1, 8});
    if (!snapAfterCompile.IsOk() || snapAfterCompile.Value().View() != snap1.Value().View()) {
        return false;
    }

    const Injection hit{2, Action::Hit, 0, 0};
    if (!app.InjectInput({9, 1, 9}, Span<const Injection>(&hit, 1)).IsOk()) {
        return false;
    }
    const StepReport step2 = app.StepHeadless({9, 1, 10}, 1);
    if (!step2.ok || step2.endTick != 2 || step2.stateHash == step1.stateHash) {
        return false;
    }

    // Reset increments worldEpoch and invalidates prior epoch tickets.
    if (!app.ResetWithSeed({9, 1, 11}, 42).IsOk() || app.Info().worldEpoch != 2 || app.Info().currentTick != 0) {
        return false;
    }
    if (app.StepHeadless({9, 1, 12}, 1).ok) {
        return false;
    }

    // Close + reopen must preserve epoch monotonicity and deterministic step hash.
    if (!app.Close().IsOk()) {
        return false;
    }
    const Result<Session> reopened = app.Open(alloc, cfg, 42);
    if (!reopened.IsOk() || reopened.Value().worldEpoch != 3 || reopened.Value().currentTick != 0) {
        return false;
    }
    const StepReport replayStep1 = app.StepHeadless({9, 3, 13}, 1);
    if (!replayStep1.ok || replayStep1.stateHash != step1.stateHash) {
        return false;
    }
    // Intentionally let ~LocalProbe() release active state without an explicit Close().
    return true;
}

} // namespace

int main() {
    if (!VerifyNegotiateBoundaries()) {
        return 1;
    }
    HeapAllocator heap;
    if (!VerifyProbeLifecycle(heap.Context())) {
        return 1;
    }
    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        return 2;
    }
    if (puts("PURITY leaks=0") == EOF) {
        return 3;
    }
    return 0;
}
