// Regression tests for Wave 2 manifest-driven runtime.workerThreads parsing,
// native multi-thread startup config plumbing (InitializeWithWorkers / InitializeWindowsPackage),
// startup diagnostics recording, and Emscripten/WASM clamp-to-0 contract (C03 / C22 / C25).
// Strictly zero-STL (ADR-0012): uses only Foundation types and C/OS headers.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "backends/null/null_device.hpp"
#include "jobs.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "windows_manifest_wiring.hpp"
#include "windows_startup.hpp"
#include "windows_worker_config.hpp"

namespace {

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::windows;

#define MWW_CHECK(expr)                                                                                                \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "MWW_FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                                        \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

[[nodiscard]] Result<Unique<rhi::NullDevice>> MakeNullDevice(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 2u * 1024u * 1024u;
    return rhi::NullDevice::Create(alloc, desc);
}

class MinimalScriptHost final : public IScriptHost2D {
public:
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
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x4D5757303031); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
};

class MinimalSim final : public IGameSimulation {
public:
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        const size_t n = sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
        if (n > 0u && sceneName.Data() != nullptr) {
            memcpy(state.sceneName, sceneName.Data(), n);
        }
        state.sceneName[n] = '\0';
        state.actorCount = 4u;
        for (uint32_t i = 0u; i < state.actorCount; ++i) {
            ActorState2D& a = state.actors[i];
            a = ActorState2D{};
            a.uuidHigh = UINT64_C(0xBEEF0001);
            a.uuidLow = static_cast<uint64_t>(i + 1u);
            a.x = 64.0f + static_cast<float>(i * 32u);
            a.y = 64.0f;
            a.width = 20.0f;
            a.height = 20.0f;
            a.active = true;
        }
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&, const ScriptTickOutput*) noexcept override {
        state.score += 1;
        return Result<void>::Success();
    }
};

void DigestToHex64(const runtime2d::presentation::LayoutDigest32& digest, char outHex[65]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < 32u; ++i) {
        outHex[i * 2u] = kHex[(digest.bytes[i] >> 4u) & 0xFu];
        outHex[i * 2u + 1u] = kHex[digest.bytes[i] & 0xFu];
    }
    outHex[64] = '\0';
}

[[nodiscard]] bool CreateDirSimple(const char* path) noexcept {
#if defined(_WIN32)
    return CreateDirectoryA(path, nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
#else
    return mkdir(path, 0755) == 0;
#endif
}

void RemoveFileSimple(const char* path) noexcept {
#if defined(_WIN32)
    (void)DeleteFileA(path);
#else
    (void)unlink(path);
#endif
}

void RemoveDirSimple(const char* path) noexcept {
#if defined(_WIN32)
    (void)RemoveDirectoryA(path);
#else
    (void)rmdir(path);
#endif
}

[[nodiscard]] bool WriteTextFile(const char* path, const char* text) noexcept {
    FILE* f = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&f, path, "wb") != 0 || f == nullptr) {
        return false;
    }
#else
    f = fopen(path, "wb");
    if (f == nullptr) {
        return false;
    }
#endif
    const size_t len = strlen(text);
    const size_t written = fwrite(text, 1u, len, f);
    fclose(f);
    return written == len;
}

[[nodiscard]] bool HasJobsInitDiagnosticLog(const Runtime2DApp& app, int32_t expectedPolicy,
                                            uint32_t expectedActualWorkers) noexcept {
    const diag::StructuredLogger* logger = app.Logger();
    if (logger == nullptr) {
        return false;
    }
    char needle[128]{};
    snprintf(needle, sizeof(needle), "requestedPolicy=%d", static_cast<int>(expectedPolicy));
    char actualNeedle[64]{};
    snprintf(actualNeedle, sizeof(actualNeedle), "actualWorkers=%u", static_cast<unsigned>(expectedActualWorkers));

    const size_t count = logger->RecordCount();
    for (size_t i = 0u; i < count; ++i) {
        diag::LogRecord rec{};
        if (!logger->CopyRecordAt(i, rec)) {
            continue;
        }
        if (strcmp(rec.category, "Runtime2D.Jobs") == 0 && strcmp(rec.localizationKey, "rt.jobs_init") == 0) {
            if (strstr(rec.redactedMessage, needle) != nullptr &&
                strstr(rec.redactedMessage, actualNeedle) != nullptr) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool TestManifestWorkerThreadParsing() noexcept {
    // 1. Direct JSON token parsing.
    int32_t policy = 99;
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView("0"), policy).IsOk() && policy == 0);
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView("1"), policy).IsOk() && policy == 1);
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView("4"), policy).IsOk() && policy == 4);
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView("8"), policy).IsOk() && policy == 8);
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView("  4  "), policy).IsOk() && policy == 4);
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView("\"auto\""), policy).IsOk() &&
              policy == static_cast<int32_t>(WorkerThreadPolicy::Auto));
    MWW_CHECK(ParseWorkerThreadsJsonValue(StringView(" \"\\u0061uto\" "), policy).IsOk() &&
              policy == static_cast<int32_t>(WorkerThreadPolicy::Auto));

    // Reject invalid standalone values: out-of-range, negatives, booleans, floats, wrong strings, null/containers.
    const char* const kInvalidValues[] = {
        "",
        "   ",
        "-2",
        "-1",
        "9",
        "99",
        "1000000",
        "99999999999999999999",
        "01",
        "2.0",
        "2.5",
        "1e1",
        "true",
        "false",
        "null",
        "\"AUTO\"",
        "\"Auto\"",
        "\"0\"",
        "\"4\"",
        "\"\"",
        "\"workers\"",
        "[]",
        "{}",
        "4 trailing",
        "\"auto\" trailing",
    };
    for (size_t i = 0u; i < sizeof(kInvalidValues) / sizeof(kInvalidValues[0]); ++i) {
        Result<void> r = ParseWorkerThreadsJsonValue(StringView(kInvalidValues[i]), policy);
        MWW_CHECK(r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
    }

    // 2. Full manifest object parsing.
    {
        // Absent runtime block defaults cleanly.
        Result<ManifestWorkerThreadConfig> r =
            ParseManifestWorkerThreadConfig(StringView("{\"schemaVersion\":1,\"target\":\"windows\"}"), 2);
        MWW_CHECK(r.IsOk());
        MWW_CHECK(!r.Value().hasRuntimeBlock && !r.Value().hasWorkerThreads);
        MWW_CHECK(r.Value().config.policy == 2);
        MWW_CHECK(r.Value().resolved.resolvedWorkers == InspectWorkerThreadPolicy(2).resolvedWorkers);
    }
    {
        // Explicit runtime: null defaults cleanly.
        Result<ManifestWorkerThreadConfig> r =
            ParseManifestWorkerThreadConfig(StringView("{\"schemaVersion\":1,\"runtime\":null}"), 0);
        MWW_CHECK(r.IsOk());
        MWW_CHECK(!r.Value().hasRuntimeBlock && !r.Value().hasWorkerThreads);
        MWW_CHECK(r.Value().config.policy == 0);
    }
    {
        // Empty runtime object defaults cleanly.
        Result<ManifestWorkerThreadConfig> r =
            ParseManifestWorkerThreadConfig(StringView("{\"schemaVersion\":1,\"runtime\":{}}"), 2);
        MWW_CHECK(r.IsOk());
        MWW_CHECK(r.Value().hasRuntimeBlock && !r.Value().hasWorkerThreads);
        MWW_CHECK(r.Value().config.policy == 2);
    }
    {
        // workerThreads = 0
        Result<ManifestWorkerThreadConfig> r = ParseManifestWorkerThreadConfig(
            StringView("{\"schemaVersion\":1,\"runtime\":{\"workerThreads\":0}}"), 2);
        MWW_CHECK(r.IsOk());
        MWW_CHECK(r.Value().hasRuntimeBlock && r.Value().hasWorkerThreads);
        MWW_CHECK(r.Value().config.policy == 0);
        MWW_CHECK(r.Value().resolved.resolvedWorkers == 0u);
    }
    {
        // workerThreads = 4
        Result<ManifestWorkerThreadConfig> r = ParseManifestWorkerThreadConfig(
            StringView("{\"schemaVersion\":1,\"runtime\":{\"workerThreads\":4}}"), 2);
        MWW_CHECK(r.IsOk());
        MWW_CHECK(r.Value().hasRuntimeBlock && r.Value().hasWorkerThreads);
        MWW_CHECK(r.Value().config.policy == 4);
        MWW_CHECK(r.Value().resolved.resolvedWorkers == InspectWorkerThreadPolicy(4).resolvedWorkers);
    }
    {
        // workerThreads = "auto"
        Result<ManifestWorkerThreadConfig> r = ParseManifestWorkerThreadConfig(
            StringView("{\"schemaVersion\":1,\"runtime\":{\"workerThreads\":\"auto\"}}"), 2);
        MWW_CHECK(r.IsOk());
        MWW_CHECK(r.Value().hasRuntimeBlock && r.Value().hasWorkerThreads);
        MWW_CHECK(r.Value().config.policy == static_cast<int32_t>(WorkerThreadPolicy::Auto));
        MWW_CHECK(r.Value().resolved.resolvedWorkers ==
                  InspectWorkerThreadPolicy(static_cast<int32_t>(WorkerThreadPolicy::Auto)).resolvedWorkers);
    }

    // Invalid manifests rejected cleanly.
    const char* const kInvalidManifests[] = {
        "{\"runtime\":{\"workerThreads\":-2}}",
        "{\"runtime\":{\"workerThreads\":-1}}",
        "{\"runtime\":{\"workerThreads\":9}}",
        "{\"runtime\":{\"workerThreads\":99}}",
        "{\"runtime\":{\"workerThreads\":true}}",
        "{\"runtime\":{\"workerThreads\":false}}",
        "{\"runtime\":{\"workerThreads\":null}}",
        "{\"runtime\":{\"workerThreads\":2.5}}",
        "{\"runtime\":{\"workerThreads\":\"AUTO\"}}",
        "{\"runtime\":{\"workerThreads\":\"4\"}}",
        "{\"runtime\":4}",
        "{\"runtime\":\"auto\"}",
        "{\"runtime\":[]}",
        "{\"runtime\":true}",
        "{\"runtime\":{\"workerThreads\":2},\"runtime\":{\"workerThreads\":4}}",
        "{\"runtime\":{\"workerThreads\":2,\"workerThreads\":4}}",
        "{\"runtime\":{\"workerThreads\":4",
        "not json",
    };
    for (size_t i = 0u; i < sizeof(kInvalidManifests) / sizeof(kInvalidManifests[0]); ++i) {
        Result<ManifestWorkerThreadConfig> r = ParseManifestWorkerThreadConfig(StringView(kInvalidManifests[i]), 2);
        MWW_CHECK(r.IsErr());
    }

    printf("MWW_MANIFEST_PARSE_PASS cases=0,4,auto,absent,invalid(-2,99,bool,float,malformed)\n");
    return true;
}

[[nodiscard]] bool TestWasmClampToZeroContract() noexcept {
    // Verify Emscripten/WASM target explicitly clamps all valid policies (0, 1..8, "auto") to 0 (InlineZero)
    // while recording requestedPolicy and clampedForPlatform honestly.
    const uint32_t hwCounts[] = {1u, 2u, 4u, 8u, 16u};
    for (size_t hi = 0u; hi < sizeof(hwCounts) / sizeof(hwCounts[0]); ++hi) {
        const uint32_t hw = hwCounts[hi];

        // Policy 0 (InlineZero): effective 0, not clamped.
        Result<PlatformWorkerResolution> r0 = ResolveWorkerPolicyForTarget(0, true, hw);
        MWW_CHECK(r0.IsOk() && r0.Value().valid);
        MWW_CHECK(r0.Value().requestedPolicy == 0);
        MWW_CHECK(r0.Value().effectiveWorkers == 0u);
        MWW_CHECK(!r0.Value().clampedForPlatform);

        // Policy 4: effective clamped to 0, requestedPolicy stays 4, clampedForPlatform == true.
        Result<PlatformWorkerResolution> r4 = ResolveWorkerPolicyForTarget(4, true, hw);
        MWW_CHECK(r4.IsOk() && r4.Value().valid);
        MWW_CHECK(r4.Value().requestedPolicy == 4);
        MWW_CHECK(r4.Value().effectiveWorkers == 0u);
        MWW_CHECK(r4.Value().clampedForPlatform);

        // Policy 8: effective clamped to 0, requestedPolicy stays 8, clampedForPlatform == true.
        Result<PlatformWorkerResolution> r8 = ResolveWorkerPolicyForTarget(8, true, hw);
        MWW_CHECK(r8.IsOk() && r8.Value().valid);
        MWW_CHECK(r8.Value().requestedPolicy == 8);
        MWW_CHECK(r8.Value().effectiveWorkers == 0u);
        MWW_CHECK(r8.Value().clampedForPlatform);

        // Policy Auto (-1): effective clamped to 0, requestedPolicy stays -1, clampedForPlatform == true.
        Result<PlatformWorkerResolution> rAuto =
            ResolveWorkerPolicyForTarget(static_cast<int32_t>(WorkerThreadPolicy::Auto), true, hw);
        MWW_CHECK(rAuto.IsOk() && rAuto.Value().valid);
        MWW_CHECK(rAuto.Value().requestedPolicy == static_cast<int32_t>(WorkerThreadPolicy::Auto));
        MWW_CHECK(rAuto.Value().effectiveWorkers == 0u);
        MWW_CHECK(rAuto.Value().clampedForPlatform);

        // Invalid policies rejected even on WASM.
        MWW_CHECK(ResolveWorkerPolicyForTarget(-2, true, hw).Code() == ErrorCode::InvalidArgument);
        MWW_CHECK(ResolveWorkerPolicyForTarget(9, true, hw).Code() == ErrorCode::InvalidArgument);
        MWW_CHECK(ResolveWorkerPolicyForTarget(99, true, hw).Code() == ErrorCode::InvalidArgument);
    }

    // Native resolution spot checks across hardware concurrency topologies.
    {
        auto n1 = ResolveWorkerPolicyForTarget(static_cast<int32_t>(WorkerThreadPolicy::Auto), false, 1u);
        MWW_CHECK(n1.IsOk() && n1.Value().effectiveWorkers == 0u && n1.Value().clampedForPlatform);
        auto n4Auto = ResolveWorkerPolicyForTarget(static_cast<int32_t>(WorkerThreadPolicy::Auto), false, 4u);
        MWW_CHECK(n4Auto.IsOk() && n4Auto.Value().effectiveWorkers == 3u && !n4Auto.Value().clampedForPlatform);
        auto n4Req4 = ResolveWorkerPolicyForTarget(4, false, 4u);
        MWW_CHECK(n4Req4.IsOk() && n4Req4.Value().effectiveWorkers == 3u && n4Req4.Value().clampedForPlatform);
        auto n4Req2 = ResolveWorkerPolicyForTarget(2, false, 4u);
        MWW_CHECK(n4Req2.IsOk() && n4Req2.Value().effectiveWorkers == 2u && !n4Req2.Value().clampedForPlatform);
        auto n16Auto = ResolveWorkerPolicyForTarget(static_cast<int32_t>(WorkerThreadPolicy::Auto), false, 16u);
        MWW_CHECK(n16Auto.IsOk() && n16Auto.Value().effectiveWorkers == 8u && n16Auto.Value().clampedForPlatform);
    }

    // Live Runtime2DApp clamped to InlineZero (0) exercises the exact WASM inline execution path.
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        MWW_CHECK(devRes.IsOk());
        MinimalSim sim;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = devRes.Value().Get();
        cfg.simulation = &sim;
        cfg.gameId = StringView("wasm_clamp_test");
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.enableUi = false;
        cfg.headless = true;
        cfg.runtimeMode = RuntimeMode::Runtime2D;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::CustomSimulation;
        cfg.simulationModeExplicit = true;
        cfg.buildId = StringView("wasm-clamp-build");
        cfg.sessionId = UINT64_C(0x5741534D);
        cfg.requireExplicitSessionIdentity = true;

        WorkerThreadConfig inlineCfg{};
        inlineCfg.policy = static_cast<int32_t>(WorkerThreadPolicy::InlineZero);
        Runtime2DApp app;
        WindowsColdStartState cold{};
        auto initRes = InitializeWindowsRuntimeWithWorkers(app, cfg, inlineCfg, &cold, true);
        MWW_CHECK(initRes.IsOk());
        MWW_CHECK(app.WorkerThreadCount() == 0u);
        MWW_CHECK(cold.resolvedWorkerThreads == 0u);
        MWW_CHECK(cold.requestedWorkerPolicy == 0);
        MWW_CHECK(HasJobsInitDiagnosticLog(app, 0, 0u));
        MWW_CHECK(app.StepFixedTicks(3u).IsOk());
        app.Shutdown();
        MWW_CHECK(devRes.Value()->WaitIdle().IsOk());
        MWW_CHECK(devRes.Value()->Stats().liveResources == 0u);
    }
    MWW_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);

    printf("MWW_WASM_CLAMP_PASS effective=0 requested=0,4,8,auto leaks=0\n");
    return true;
}

[[nodiscard]] bool WriteTestPackageDir(const char* dirPath, const char* buildId, const char* manifestRuntimeField,
                                       const char* bootstrapRuntimeField) noexcept {
    char contentDir[512]{};
    char bootPath[512]{};
    char manifestPath[512]{};
    snprintf(contentDir, sizeof(contentDir), "%s/content", dirPath);
    snprintf(bootPath, sizeof(bootPath), "%s/content/bootstrap.pak", dirPath);
    snprintf(manifestPath, sizeof(manifestPath), "%s/build-manifest.json", dirPath);
    if (!CreateDirSimple(dirPath) || !CreateDirSimple(contentDir)) {
        return false;
    }

    char bootJson[1024]{};
    if (bootstrapRuntimeField != nullptr && *bootstrapRuntimeField != '\0') {
        snprintf(bootJson, sizeof(bootJson),
                 "{\"buildId\":\"%s\",\"gameId\":\"mww_pkg_game\",%s}", buildId, bootstrapRuntimeField);
    } else {
        snprintf(bootJson, sizeof(bootJson),
                 "{\"buildId\":\"%s\",\"gameId\":\"mww_pkg_game\"}", buildId);
    }
    if (!WriteTextFile(bootPath, bootJson)) {
        return false;
    }

    const size_t bootLen = strlen(bootJson);
    const runtime2d::presentation::LayoutDigest32 bootSha =
        runtime2d::presentation::ComputeSha256(
            Span<const uint8_t>(reinterpret_cast<const uint8_t*>(bootJson), bootLen));
    char bootHex[65]{};
    DigestToHex64(bootSha, bootHex);

    char manifestJson[2048]{};
    if (manifestRuntimeField != nullptr && *manifestRuntimeField != '\0') {
        snprintf(manifestJson, sizeof(manifestJson),
                 "{\"schemaVersion\":1,\"engineABI\":1,\"target\":\"windows\",\"buildId\":\"%s\","
                 "\"gameId\":\"mww_pkg_game\",\"capabilityTable\":{\"gpuBackend\":\"D3D12\"},"
                 "%s,"
                 "\"artifacts\":[{\"path\":\"content/bootstrap.pak\",\"bundleId\":\"bootstrap\","
                 "\"sizeBytes\":%llu,\"sha256\":\"%s\"}]}",
                 buildId, manifestRuntimeField, static_cast<unsigned long long>(bootLen), bootHex);
    } else {
        snprintf(manifestJson, sizeof(manifestJson),
                 "{\"schemaVersion\":1,\"engineABI\":1,\"target\":\"windows\",\"buildId\":\"%s\","
                 "\"gameId\":\"mww_pkg_game\",\"capabilityTable\":{\"gpuBackend\":\"D3D12\"},"
                 "\"artifacts\":[{\"path\":\"content/bootstrap.pak\",\"bundleId\":\"bootstrap\","
                 "\"sizeBytes\":%llu,\"sha256\":\"%s\"}]}",
                 buildId, static_cast<unsigned long long>(bootLen), bootHex);
    }
    return WriteTextFile(manifestPath, manifestJson);
}

void CleanupTestPackageDir(const char* dirPath) noexcept {
    char p[512]{};
    snprintf(p, sizeof(p), "%s/content/bootstrap.pak", dirPath);
    RemoveFileSimple(p);
    snprintf(p, sizeof(p), "%s/content", dirPath);
    RemoveDirSimple(p);
    snprintf(p, sizeof(p), "%s/build-manifest.json", dirPath);
    RemoveFileSimple(p);
    RemoveDirSimple(dirPath);
}

[[nodiscard]] bool TestNativeStartupConfigPlumbingAndDiagnostics() noexcept {
    // 1. Direct InitializeWindowsRuntimeWithWorkers (calls Runtime2DApp::InitializeWithWorkers)
    //    across policies 0, 4, and "auto" (-1).
    const int32_t directPolicies[] = {0, 4, static_cast<int32_t>(WorkerThreadPolicy::Auto)};
    for (size_t i = 0u; i < sizeof(directPolicies) / sizeof(directPolicies[0]); ++i) {
        const int32_t policy = directPolicies[i];
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            MWW_CHECK(devRes.IsOk());
            MinimalSim sim;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = devRes.Value().Get();
            cfg.simulation = &sim;
            cfg.gameId = StringView("mww_direct_mt");
            cfg.initialSceneName = StringView("arena");
            cfg.initialLocale = StringView("en-US");
            cfg.enableUi = false;
            cfg.headless = true;
            cfg.runtimeMode = RuntimeMode::Runtime2D;
            cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfg.simulationMode = SimulationMode::CustomSimulation;
            cfg.simulationModeExplicit = true;
            cfg.buildId = StringView("mww-direct-build");
            cfg.sessionId = UINT64_C(0x4D575710) + static_cast<uint64_t>(i);
            cfg.requireExplicitSessionIdentity = true;

            WorkerThreadConfig wcfg{};
            wcfg.policy = policy;
            wcfg.visibilityChunkSize = 32u;
            wcfg.transformChunkSize = 32u;

            Runtime2DApp app;
            WindowsColdStartState cold{};
            auto initRes = InitializeWindowsRuntimeWithWorkers(app, cfg, wcfg, &cold, true);
            MWW_CHECK(initRes.IsOk());

            const ResolvedWorkerThreadConfig expected = InspectWorkerThreadPolicy(policy);
            MWW_CHECK(expected.valid);
            MWW_CHECK(app.WorkerThreadCount() == expected.resolvedWorkers);
            MWW_CHECK(initRes.Value().configuredPolicy == policy);
            MWW_CHECK(initRes.Value().activeWorkerCount == expected.resolvedWorkers);
            MWW_CHECK(cold.workerConfigFromManifest);
            MWW_CHECK(cold.requestedWorkerPolicy == policy);
            MWW_CHECK(cold.resolvedWorkerThreads == expected.resolvedWorkers);
            MWW_CHECK(cold.hardwareConcurrency == expected.hardwareConcurrency);
            MWW_CHECK(HasJobsInitDiagnosticLog(app, policy, expected.resolvedWorkers));

            char diagBuf[160]{};
            const size_t diagLen = FormatWorkerStartupDiagnostics(
                diagBuf, sizeof(diagBuf), cold.requestedWorkerPolicy, cold.resolvedWorkerThreads,
                cold.hardwareConcurrency, cold.workerConfigFromManifest, cold.workerClampedForPlatform);
            MWW_CHECK(diagLen > 0u);
            if (policy == static_cast<int32_t>(WorkerThreadPolicy::Auto)) {
                MWW_CHECK(strstr(diagBuf, "workerPolicy=auto") != nullptr);
            } else {
                char expectedTag[32]{};
                snprintf(expectedTag, sizeof(expectedTag), "workerPolicy=%d", static_cast<int>(policy));
                MWW_CHECK(strstr(diagBuf, expectedTag) != nullptr);
            }
            MWW_CHECK(strstr(diagBuf, "source=manifest") != nullptr);

            MWW_CHECK(app.StepFixedTicks(4u).IsOk());
            MWW_CHECK(app.RenderFrame().IsOk());
            app.Shutdown();
            MWW_CHECK(devRes.Value()->WaitIdle().IsOk());
            MWW_CHECK(devRes.Value()->Stats().liveResources == 0u);
        }
        MWW_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    // 2. End-to-end Windows package manifest wiring via InitializeWindowsPackage + LoadWindowsManifestWorkerConfig.
    char tempRoot[256]{};
#if defined(_WIN32)
    const DWORD tlen = GetTempPathA(static_cast<DWORD>(sizeof(tempRoot)), tempRoot);
    MWW_CHECK(tlen > 0u && tlen < sizeof(tempRoot));
    const unsigned pid = static_cast<unsigned>(GetCurrentProcessId());
#else
    snprintf(tempRoot, sizeof(tempRoot), "/tmp/");
    const unsigned pid = static_cast<unsigned>(getpid());
#endif

    struct PackageCase {
        const char* suffix;
        const char* manifestRuntime;
        const char* bootstrapRuntime;
        int expectedExit;
        int32_t expectedPolicy;
        bool expectFromManifest;
    };
    const PackageCase cases[] = {
        {"absent", nullptr, nullptr, 0, 2, false},
        {"zero", "\"runtime\":{\"workerThreads\":0}", "\"runtime\":{\"workerThreads\":0}", 0, 0, true},
        {"four", "\"runtime\":{\"workerThreads\":4}", "\"runtime\":{\"workerThreads\":4}", 0, 4, true},
        {"auto", "\"runtime\":{\"workerThreads\":\"auto\"}", "\"runtime\":{\"workerThreads\":\"auto\"}", 0,
         static_cast<int32_t>(WorkerThreadPolicy::Auto), true},
        {"bad_neg2", "\"runtime\":{\"workerThreads\":-2}", "\"runtime\":{\"workerThreads\":-2}", 17, 0, false},
        {"bad_99", "\"runtime\":{\"workerThreads\":99}", "\"runtime\":{\"workerThreads\":99}", 17, 0, false},
        {"bad_bool", "\"runtime\":{\"workerThreads\":true}", "\"runtime\":{\"workerThreads\":true}", 17, 0, false},
        {"mismatch", "\"runtime\":{\"workerThreads\":4}", "\"runtime\":{\"workerThreads\":2}", 17, 0, false},
    };

    for (size_t ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
        const PackageCase& c = cases[ci];
        char pkgDir[384]{};
        snprintf(pkgDir, sizeof(pkgDir), "%snova_mww_%u_%s", tempRoot, pid, c.suffix);
        CleanupTestPackageDir(pkgDir);
        MWW_CHECK(WriteTestPackageDir(pkgDir, "mww-pkg-build", c.manifestRuntime, c.bootstrapRuntime));

        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        bool ok = true;
        {
            auto devRes = MakeNullDevice(alloc);
            if (!devRes.IsOk()) {
                ok = false;
            } else {
                MinimalScriptHost script;
                ProjectConfig cfg{};
                cfg.allocator = alloc;
                cfg.device = devRes.Value().Get();
                cfg.scriptHost = &script;
                cfg.gameId = StringView("mww_pkg_game");
                cfg.initialSceneName = StringView("arena");
                cfg.initialLocale = StringView("en-US");
                cfg.enableUi = false;
                cfg.headless = true;
                cfg.workerThreadCount = 2u; // Default when absent in manifest
                cfg.runtimeMode = RuntimeMode::Runtime2D;
                cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
                cfg.simulationMode = SimulationMode::ScriptDriven;
                cfg.simulationModeExplicit = true;
                cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
                cfg.buildId = StringView("mww-pkg-build");
                cfg.sessionId = UINT64_C(0x4D575790) + static_cast<uint64_t>(ci);
                cfg.requireExplicitSessionIdentity = true;

                GamePackage pkg{};
                pkg.packageDir = StringView(pkgDir);
                pkg.ready = [](Runtime2DApp& live) noexcept { return live.IsInitialized(); };
                pkg.error = []() noexcept { return Error{ErrorCode::InvalidState, "MWW", "ready error"}; };

                Runtime2DApp app;
                WindowsColdStartState cold{};
                const WindowsStartupResult startup = InitializeWindowsPackage(
                    app, cfg, pkg, cold,
                    [](Runtime2DApp& live) noexcept -> Result<void> { return live.SetPresentationVfxBackend({}); });

                if (startup.exitCode != c.expectedExit) {
                    fprintf(stderr, "MWW_CASE_FAIL %s: expected exit=%d got=%d stage=%s\n", c.suffix, c.expectedExit,
                            startup.exitCode, startup.stage ? startup.stage : "(null)");
                    ok = false;
                } else if (c.expectedExit == 0) {
                    const ResolvedWorkerThreadConfig exp = InspectWorkerThreadPolicy(c.expectedPolicy);
                    if (!app.IsInitialized() || !cold.manifestLoaded ||
                        app.WorkerThreadCount() != exp.resolvedWorkers ||
                        app.QueryJobDiagnostics().configuredPolicy != c.expectedPolicy ||
                        cold.workerConfigFromManifest != c.expectFromManifest ||
                        cold.requestedWorkerPolicy != c.expectedPolicy ||
                        cold.resolvedWorkerThreads != exp.resolvedWorkers ||
                        !HasJobsInitDiagnosticLog(app, c.expectedPolicy, exp.resolvedWorkers)) {
                        fprintf(stderr, "MWW_CASE_FAIL %s: worker diag mismatch active=%u exp=%u\n", c.suffix,
                                static_cast<unsigned>(app.WorkerThreadCount()),
                                static_cast<unsigned>(exp.resolvedWorkers));
                        ok = false;
                    }
                } else {
                    if (app.IsInitialized()) {
                        fprintf(stderr, "MWW_CASE_FAIL %s: failed startup left app initialized\n", c.suffix);
                        ok = false;
                    }
                }

                app.Shutdown();
                if (!devRes.Value()->WaitIdle().IsOk() || devRes.Value()->Stats().liveResources != 0u) {
                    ok = false;
                }
            }
        }
        CleanupTestPackageDir(pkgDir);
        MWW_CHECK(ok);
        MWW_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    printf("MWW_NATIVE_PLUMBING_PASS direct=0,4,auto package=absent,0,4,auto,invalid,mismatch leaks=0\n");
    return true;
}

} // namespace

int main() {
    if (!TestManifestWorkerThreadParsing()) {
        return 1;
    }
    if (!TestWasmClampToZeroContract()) {
        return 1;
    }
    if (!TestNativeStartupConfigPlumbingAndDiagnostics()) {
        return 1;
    }
    printf("MWW_ALL_PASS leaks=0\n");
    return 0;
}
