#include "ai_probe.hpp"
#include "localization.hpp"
#include "qa_reload_bridge.hpp"
#include "vfx.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

// ---- Compile-time zero-exceptions, zero-RTTI, and zero-STL-container-header checks ----
#if defined(__cpp_exceptions) && __cpp_exceptions
#error "qa_purity_probe must compile with exceptions disabled (-fno-exceptions / /EHs-c-)"
#endif
#if defined(_CPPUNWIND)
#error "qa_purity_probe must compile with MSVC unwind exceptions disabled (/EHs-c-)"
#endif
#if defined(__cpp_rtti) && __cpp_rtti
#error "qa_purity_probe must compile with RTTI disabled (-fno-rtti / /GR-)"
#endif
#if defined(_CPPRTTI)
#error "qa_purity_probe must compile with MSVC RTTI disabled (/GR-)"
#endif

#if defined(_LIBCPP_VECTOR) || defined(_GLIBCXX_VECTOR) || defined(_VECTOR_)
#error "Forbidden STL header <vector> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_STRING) || defined(_GLIBCXX_STRING) || defined(_STRING_)
#error "Forbidden STL header <string> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_STRING_VIEW) || defined(_GLIBCXX_STRING_VIEW) || defined(_STRING_VIEW_)
#error "Forbidden STL header <string_view> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_MAP) || defined(_GLIBCXX_MAP) || defined(_MAP_)
#error "Forbidden STL header <map> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_UNORDERED_MAP) || defined(_GLIBCXX_UNORDERED_MAP) || defined(_UNORDERED_MAP_)
#error "Forbidden STL header <unordered_map> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_SET) || defined(_GLIBCXX_SET) || defined(_SET_)
#error "Forbidden STL header <set> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_UNORDERED_SET) || defined(_GLIBCXX_UNORDERED_SET) || defined(_UNORDERED_SET_)
#error "Forbidden STL header <unordered_set> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_LIST) || defined(_GLIBCXX_LIST) || defined(_LIST_)
#error "Forbidden STL header <list> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_DEQUE) || defined(_GLIBCXX_DEQUE) || defined(_DEQUE_)
#error "Forbidden STL header <deque> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_IOSTREAM) || defined(_GLIBCXX_IOSTREAM) || defined(_IOSTREAM_)
#error "Forbidden STL header <iostream> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_FSTREAM) || defined(_GLIBCXX_FSTREAM) || defined(_FSTREAM_)
#error "Forbidden STL header <fstream> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_SSTREAM) || defined(_GLIBCXX_SSTREAM) || defined(_SSTREAM_)
#error "Forbidden STL header <sstream> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_FUNCTIONAL) || defined(_GLIBCXX_FUNCTIONAL) || defined(_FUNCTIONAL_)
#error "Forbidden STL header <functional> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_ALGORITHM) || defined(_GLIBCXX_ALGORITHM) || defined(_ALGORITHM_)
#error "Forbidden STL header <algorithm> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_SPAN) || defined(_GLIBCXX_SPAN) || defined(_SPAN_)
#error "Forbidden STL header <span> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_OPTIONAL) || defined(_GLIBCXX_OPTIONAL) || defined(_OPTIONAL_)
#error "Forbidden STL header <optional> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_VARIANT) || defined(_GLIBCXX_VARIANT) || defined(_VARIANT_)
#error "Forbidden STL header <variant> leaked into qa_purity_probe"
#endif
#if defined(_LIBCPP_REGEX) || defined(_GLIBCXX_REGEX) || defined(_REGEX_)
#error "Forbidden STL header <regex> leaked into qa_purity_probe"
#endif

namespace {

using namespace nova;

// ---- Compile-time Foundation ABI checks ----
static_assert(std::is_standard_layout_v<AllocatorContext>);
static_assert(std::is_trivially_copyable_v<AllocatorContext>);
static_assert(sizeof(AllocatorContext) >= 3u * sizeof(void*) + sizeof(uint64_t));
static_assert(std::is_standard_layout_v<StringView>);
static_assert(std::is_trivially_copyable_v<StringView>);
static_assert(sizeof(StringView) == sizeof(const char*) + sizeof(size_t));
static_assert(std::is_standard_layout_v<Span<const uint8_t>>);
static_assert(std::is_trivially_copyable_v<Span<const uint8_t>>);
static_assert(std::is_trivially_copyable_v<Error>);
static_assert(std::is_nothrow_destructible_v<Error>);
static_assert(std::is_enum_v<ErrorCode> && !std::is_convertible_v<ErrorCode, int>);
static_assert(std::is_final_v<HeapAllocator>);
static_assert(!std::is_copy_constructible_v<HeapAllocator>);
static_assert(!std::is_copy_assignable_v<HeapAllocator>);
static_assert(std::is_nothrow_move_constructible_v<String>);
static_assert(std::is_nothrow_move_constructible_v<Array<uint8_t>>);

// ---- Compile-time QA Reload Bridge ABI & limit sync checks ----
static_assert(std::is_standard_layout_v<qa::QaReloadResult>);
static_assert(std::is_trivially_copyable_v<qa::QaReloadResult>);
static_assert(std::is_default_constructible_v<qa::QaReloadResult>);
static_assert(std::is_nothrow_destructible_v<qa::QaReloadResult>);
static_assert(std::is_standard_layout_v<qa::QaReloadSnapshot>);
static_assert(std::is_trivially_copyable_v<qa::QaReloadSnapshot>);
static_assert(std::is_standard_layout_v<qa::QaReloadDiagnostic>);
static_assert(std::is_trivially_copyable_v<qa::QaReloadDiagnostic>);
static_assert(std::is_standard_layout_v<qa::QaOomRollbackReport>);
static_assert(std::is_trivially_copyable_v<qa::QaOomRollbackReport>);
static_assert(std::is_enum_v<qa::QaScriptStatus> && sizeof(qa::QaScriptStatus) == 1u);
static_assert(!std::is_convertible_v<qa::QaScriptStatus, int>);
static_assert(std::is_final_v<qa::QaFailingAllocator>);
static_assert(!std::is_copy_constructible_v<qa::QaFailingAllocator>);
static_assert(!std::is_copy_assignable_v<qa::QaFailingAllocator>);
static_assert(std::is_base_of_v<IAllocator, qa::QaFailingAllocator>);
static_assert(std::is_same_v<decltype(&qa::RunReloadPurityCheck), bool (*)(AllocatorContext) noexcept>);
static_assert(std::is_same_v<decltype(&qa::RunReloadQa02Flow), qa::QaReloadResult (*)(AllocatorContext) noexcept>);
static_assert(qa::kMaxQaScriptBytes == probe::kMaxBytes);
static_assert(qa::kMaxQaVirtualPathBytes + 1u == sizeof(probe::Diagnostic::file));
static_assert(qa::kMaxQaDiagnosticBytes + 1u == sizeof(probe::Diagnostic::message));

// ---- Compile-time AI Probe ABI & boundary checks ----
static_assert(std::is_standard_layout_v<probe::Session>);
static_assert(std::is_trivially_copyable_v<probe::Session>);
static_assert(std::is_standard_layout_v<probe::Request>);
static_assert(std::is_trivially_copyable_v<probe::Request>);
static_assert(std::is_standard_layout_v<probe::FileUpdate>);
static_assert(std::is_trivially_copyable_v<probe::FileUpdate>);
static_assert(std::is_standard_layout_v<probe::Diagnostic>);
static_assert(std::is_trivially_copyable_v<probe::Diagnostic>);
static_assert(std::is_standard_layout_v<probe::CompileCheckReport>);
static_assert(std::is_trivially_copyable_v<probe::CompileCheckReport>);
static_assert(std::is_standard_layout_v<probe::StepReport>);
static_assert(std::is_trivially_copyable_v<probe::StepReport>);
static_assert(std::is_standard_layout_v<probe::Injection>);
static_assert(std::is_trivially_copyable_v<probe::Injection>);
static_assert(std::is_standard_layout_v<probe::ReloadReport>);
static_assert(std::is_trivially_copyable_v<probe::ReloadReport>);
static_assert(std::is_standard_layout_v<probe::ViewState>);
static_assert(std::is_trivially_copyable_v<probe::ViewState>);
static_assert(std::is_standard_layout_v<probe::CaptureMetrics>);
static_assert(std::is_trivially_copyable_v<probe::CaptureMetrics>);
static_assert(std::is_standard_layout_v<probe::ObservationStats>);
static_assert(std::is_trivially_copyable_v<probe::ObservationStats>);
static_assert(std::is_final_v<probe::LocalProbe>);
static_assert(std::is_base_of_v<probe::IAIProbe, probe::LocalProbe>);
static_assert(!std::is_copy_constructible_v<probe::LocalProbe>);
static_assert(!std::is_copy_assignable_v<probe::LocalProbe>);
static_assert(std::is_enum_v<probe::CaptureSource> && sizeof(probe::CaptureSource) == 1u);
static_assert(!probe::IsHardwareGpuSource(probe::CaptureSource::None));
static_assert(!probe::IsHardwareGpuSource(probe::CaptureSource::SoftwareOffscreen));
static_assert(probe::IsHardwareGpuSource(probe::CaptureSource::GpuVulkan));
static_assert(probe::IsHardwareGpuSource(probe::CaptureSource::GpuWebGL2));
static_assert(probe::IsHardwareGpuSource(probe::CaptureSource::GpuMetal));
static_assert(probe::IsHardwareGpuSource(probe::CaptureSource::GpuD3D12));
static_assert(probe::IsHardwareGpuSource(probe::CaptureSource::GpuGles3));
static_assert(probe::kMaxTicksPerRequest == 600u);
static_assert(probe::kMaxFiles == 4u);
static_assert(probe::kMaxBytes == 4096u);
static_assert(probe::kMaxQueuedInputs == 64u);

// ---- Compile-time Localization & VFX ABI checks ----
static_assert(std::is_enum_v<i18n::PointerReleaseResult> && sizeof(i18n::PointerReleaseResult) == 1u);
static_assert(std::is_enum_v<i18n::CapabilityStatus> && sizeof(i18n::CapabilityStatus) == 1u);
static_assert(std::is_standard_layout_v<i18n::LocaleFailure>);
static_assert(std::is_trivially_copyable_v<i18n::LocaleFailure>);
static_assert(std::is_standard_layout_v<i18n::LocaleCosts>);
static_assert(std::is_trivially_copyable_v<i18n::LocaleCosts>);
static_assert(std::is_standard_layout_v<i18n::SubscriptionHandle>);
static_assert(std::is_trivially_copyable_v<i18n::SubscriptionHandle>);
static_assert(std::is_standard_layout_v<i18n::ComplexTextCapabilities>);
static_assert(std::is_trivially_copyable_v<i18n::ComplexTextCapabilities>);
static_assert(std::is_standard_layout_v<vfx::EffectInstanceHandle>);
static_assert(std::is_trivially_copyable_v<vfx::EffectInstanceHandle>);
static_assert(sizeof(vfx::EffectInstanceHandle) == 8u);
static_assert(!std::is_copy_constructible_v<vfx::VfxSystem>);
static_assert(!std::is_copy_assignable_v<vfx::VfxSystem>);

// ---- Compile-time constexpr reload bridge invariant checks ----
constexpr bool VerifyReloadBridgeCompileTimeContracts() noexcept {
    constexpr qa::QaReloadSnapshot before{1u, UINT64_C(0xAAAABBBBCCCCDDDD), 1u, 10, 0, true};
    constexpr qa::QaReloadSnapshot afterGood{2u, UINT64_C(0x1111222233334444), 1u, 10, 1, true};
    constexpr qa::QaReloadSnapshot afterSameDigest{2u, UINT64_C(0xAAAABBBBCCCCDDDD), 1u, 10, 1, true};
    constexpr qa::QaReloadSnapshot afterScoreLost{2u, UINT64_C(0x1111222233334444), 1u, 0, 1, true};
    constexpr qa::QaReloadSnapshot afterMutatedOnFail{2u, UINT64_C(0xAAAABBBBCCCCDDDD), 1u, 10, 0, true};

    if (!qa::VerifyGoodReloadTransition(before, afterGood)) {
        return false;
    }
    if (qa::VerifyGoodReloadTransition(before, afterSameDigest) ||
        qa::VerifyGoodReloadTransition(before, afterScoreLost) ||
        qa::VerifyGoodReloadTransition(afterGood, before)) {
        return false;
    }
    if (!qa::VerifyFailedReloadPreservation(before, before, 2u)) {
        return false;
    }
    if (qa::VerifyFailedReloadPreservation(before, afterMutatedOnFail, 2u) ||
        qa::VerifyFailedReloadPreservation(before, before, 1u)) {
        return false;
    }

    constexpr qa::QaReloadResult goodResult{true, 10, 10, 1, 30, 2u, 1u, true, 2u, 50};
    constexpr qa::QaReloadResult badVersionResult{true, 10, 10, 1, 30, 2u, 1u, true, 3u, 50};
    constexpr qa::QaReloadResult badScoreResult{true, 10, 0, 1, 30, 2u, 1u, true, 2u, 50};
    return qa::ValidateQaReloadResult(goodResult) && !qa::ValidateQaReloadResult(badVersionResult) &&
           !qa::ValidateQaReloadResult(badScoreResult) && qa::RunReloadBridgeGuardSelfTest();
}

static_assert(VerifyReloadBridgeCompileTimeContracts(),
              "QA reload bridge compile-time invariants must hold");

} // namespace

int main() {
    using namespace nova;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();

        // Pure headless probe check: CaptureFramePng and CaptureFrameGpu MUST fail with UnsupportedPlatform.
        probe::LocalProbe probe;
        probe::Config cfg{7001u, 101u};
        cfg.profile = probe::BuildProfile::Development;
        cfg.local = true;
        cfg.dom = nullptr;
        cfg.pixels = nullptr;
        auto opened = probe.Open(alloc, cfg, 42u);
        if (!opened) {
            return 1;
        }
        auto capErr = probe.CaptureFramePng({7001u, opened.Value().worldEpoch, 1u});
        if (capErr.IsOk() || capErr.GetError().code != ErrorCode::UnsupportedPlatform) {
            return 2;
        }
        auto gpuCapErr = probe.CaptureFrameGpu({7001u, opened.Value().worldEpoch, 2u});
        if (gpuCapErr.IsOk() || gpuCapErr.GetError().code != ErrorCode::UnsupportedPlatform) {
            return 2;
        }

        // Verify null, empty, and oversized script patches fail closed on CompileCheck.
        const probe::FileUpdate emptyPatch{"res://patch/game.das", StringView("", 0u)};
        const probe::CompileCheckReport emptyReport =
            probe.CompileCheck({7001u, opened.Value().worldEpoch, 3u}, {&emptyPatch, 1u});
        if (emptyReport.ok || emptyReport.count != 1u ||
            emptyReport.diagnostics[0].code != ErrorCode::QuotaExceeded) {
            return 8;
        }

        char oversizedBuf[probe::kMaxBytes + 2u];
        for (size_t i = 0u; i <= probe::kMaxBytes; ++i) {
            oversizedBuf[i] = 'a';
        }
        oversizedBuf[probe::kMaxBytes + 1u] = '\0';
        const probe::FileUpdate oversizedPatch{"res://patch/game.das",
                                               StringView(oversizedBuf, probe::kMaxBytes + 1u)};
        const probe::CompileCheckReport oversizedReport =
            probe.CompileCheck({7001u, opened.Value().worldEpoch, 4u}, {&oversizedPatch, 1u});
        if (oversizedReport.ok || oversizedReport.count != 1u ||
            oversizedReport.diagnostics[0].code != ErrorCode::QuotaExceeded) {
            return 9;
        }

        // Pure CPU VFX capability check (zero GPU backend).
        const rhi::DeviceCaps headlessCaps{};
        const vfx::SimCapabilityReport gpuCheck = vfx::EvaluateSimCapability(headlessCaps, vfx::SimMode::ForceGpu);
        if (gpuCheck.supported) {
            return 3;
        }

        // Pure localization check.
        i18n::LocalizationServer loc(alloc);
        if (!loc.AddLocaleNode("en-US") || !loc.BuildFallbackGraph()) {
            return 4;
        }

        // Pure reload session check: invalid allocator rejected, valid allocator passes, OOM rollback clean.
        if (qa::RunReloadPurityCheckHardened(AllocatorContext{})) {
            return 5;
        }
        if (!qa::RunReloadPurityCheckHardened(alloc)) {
            return 6;
        }
        const qa::QaReloadAuditResult reloadAudit = qa::RunReloadQa02FlowHardened(alloc);
        if (!reloadAudit.ok || !reloadAudit.oom.ok || reloadAudit.oom.totalLeaks != 0u) {
            return 10;
        }
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (leaks != 0u) {
        printf("NOVA_QA_PURITY fail leaks=%llu\n", static_cast<unsigned long long>(leaks));
        return 7;
    }
    puts("NOVA_QA_PURITY ok leaks=0");
    return 0;
}
