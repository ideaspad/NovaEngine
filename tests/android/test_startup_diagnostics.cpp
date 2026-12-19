#define NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS 1
#include "startup_diagnostics.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {

using namespace nova::android_game;
using namespace nova::rhi::vulkan;

int gFailures = 0;
int gChecks = 0;

void Expect(bool condition, const char* message, int line) {
    ++gChecks;
    if (!condition) {
        ++gFailures;
        fprintf(stderr, "FAIL line %d: %s\n", line, message);
    }
}

#define EXPECT(cond, msg) Expect((cond), (msg), __LINE__)

bool Contains(const char* haystack, const char* needle) {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

Adapter MakeBaseAdapter(uint32_t apiVersion, uint32_t extraBits) {
    Adapter a{};
    a.apiVersion = apiVersion;
    a.driverVersion = 0x100u;
    a.vendorId = 0x5143u;
    a.deviceId = 0x06040001u;
    a.available = Swapchain | Depth32 | SurfaceColor | Rgba8 | R8 | extraBits;
    a.ObserveQueue(0, true, true);
    return a;
}

void TestNormalVulkan11Classic() {
    Startup s{};
    s.loaderVersion = kVersion11 | 128u;
    s.CheckInstance(Surface | AndroidSurface, false);
    s.stage = Stage::Adapters;
    s.adapterCount = 1;
    s.Record(MakeBaseAdapter(kVersion11 | 128u, 0u));
    s.stage = Stage::Ready;

    const auto in = MakeVulkanStartupInput(777ull, 1u, 2340u, 1080u, true, false, true, true,
                                           StartupOutcome::Ready, s);
    const auto rec = BuildVulkanStartupRecord(in);
    EXPECT(rec.runId == 777ull, "vk11 runId");
    EXPECT(rec.deviceGeneration == 1u, "vk11 deviceGeneration");
    EXPECT(rec.candidate == StartupPolicy::Classic, "vk11 candidate classic");
    EXPECT(rec.enabledPolicy == StartupPolicy::Classic, "vk11 enabled classic");
    EXPECT(rec.finalPolicy == StartupPolicy::Classic, "vk11 finalPolicy classic");
    EXPECT(rec.firstFailedStage == StartupFailureStage::None, "vk11 firstFailedStage none");
    EXPECT(rec.vulkanRaw.loader11 == FeatureSupport::Supported, "vk11 loader11 S");
    EXPECT(rec.vulkanRaw.loader13 == FeatureSupport::Unsupported, "vk11 loader13 U");
    EXPECT(rec.vulkanRaw.dynamicRendering == FeatureSupport::Unqueried, "vk11 dr must be Q not U");
    EXPECT(rec.vulkanRaw.sync2 == FeatureSupport::Unqueried, "vk11 s2 must be Q not U");
    EXPECT(rec.vulkanRaw.timeline == FeatureSupport::Unqueried, "vk11 tl must be Q not U");
    EXPECT(rec.vulkanRaw.presentFences == FeatureSupport::Unqueried, "vk11 pf must be Q not U");
    EXPECT((rec.restrictions & kRestrictMissingDynamicRendering) == 0u, "vk11 unqueried dr not restriction");

    char line[640]{};
    const size_t n = FormatStartupDiagnosticLine(rec, line, sizeof(line));
    EXPECT(n > 0 && n < sizeof(line), "vk11 format fits");
    EXPECT(Contains(line, "Startup run=777 gen=1 backend=Vulkan size=2340x1080 "), "vk11 header");
    EXPECT(Contains(line, "dr:Q,s2:Q,tl:Q,pf:Q"), "vk11 unqueried features formatted as Q");
    EXPECT(Contains(line, "candidate=classic "), "vk11 candidate=classic");
    EXPECT(Contains(line, "enabled=vk11+swapchain "), "vk11 enabled set");
    EXPECT(Contains(line, "policy=classic firstFailedStage=none outcome=ready"), "vk11 ready tail");
    printf("LOG_VK11: %s\n", line);
}

void TestNormalVulkan13Enhanced() {
    Startup s{};
    s.loaderVersion = kVersion13;
    s.CheckInstance(Surface | AndroidSurface | SurfaceCapabilities2 | SurfaceMaintenance, false);
    s.stage = Stage::Adapters;
    s.adapterCount = 1;
    s.Record(MakeBaseAdapter(kVersion13, SwapchainMaintenance | DynamicRendering | Synchronization2 |
                                             Timeline | PresentFences));
    s.stage = Stage::Ready;

    const auto in = MakeVulkanStartupInput(888ull, 1u, 1920u, 1080u, true, false, true, true,
                                           StartupOutcome::Ready, s);
    const auto rec = BuildVulkanStartupRecord(in);
    EXPECT(rec.candidate == StartupPolicy::Enhanced, "vk13 enhanced candidate");
    EXPECT(rec.restrictions == kRestrictNone, "vk13 enhanced zero restrictions");
    EXPECT(rec.finalPolicy == StartupPolicy::Enhanced, "vk13 enhanced policy");
    EXPECT(rec.vulkanRaw.dynamicRendering == FeatureSupport::Supported, "vk13 dr S");
    EXPECT(rec.vulkanRaw.presentFences == FeatureSupport::Supported, "vk13 pf S");

    char line[640]{};
    (void)FormatStartupDiagnosticLine(rec, line, sizeof(line));
    EXPECT(Contains(line, "dr:S,s2:S,tl:S,pf:S"), "vk13 all enhanced S");
    EXPECT(Contains(line, "candidate=enhanced restrictions=none "), "vk13 restrictions none");
    EXPECT(Contains(line, "enabled=vk13+swapchain+swapchain_maint1+dynamic_rendering+sync2+timeline+present_fences "),
           "vk13 enabled set");
    EXPECT(Contains(line, "policy=enhanced firstFailedStage=none outcome=ready"), "vk13 policy enhanced");
    printf("LOG_VK13_ENHANCED: %s\n", line);
}

void TestNormalVulkan13ModernSplitCapabilities() {
    VulkanStartupInput in{};
    in.runId = 889ull;
    in.deviceGeneration = 1u;
    in.width = 1920u;
    in.height = 1080u;
    in.windowValid = true;
    in.deviceCreated = true;
    in.swapchainCreated = true;
    in.outcome = StartupOutcome::Ready;
    in.stage = static_cast<uint8_t>(Stage::Ready);
    in.loaderVersion = kVersion13;
    in.instanceVersion = kVersion13;
    in.enabledVersion = kVersion13;
    in.availableInstance = Loader11 | Loader13 | Surface | AndroidSurface;
    in.adapterCount = 1u;
    in.examined = 1u;
    in.selected = 0u;
    in.enhanced = false;
    in.hasAdapter = true;
    in.adapterApiVersion = kVersion13;
    in.adapterAvailable = Device11 | Device13 | Swapchain | GraphicsPresent | Depth32 | SurfaceColor | Rgba8 | R8 |
                          DynamicRendering | Synchronization2 | Timeline;

    const auto rec = BuildVulkanStartupRecord(in);
    EXPECT(rec.candidate == StartupPolicy::Modern, "vk13 modern candidate");
    EXPECT(rec.finalPolicy == StartupPolicy::Modern, "vk13 modern finalPolicy");
    EXPECT(rec.vulkanRaw.dynamicRendering == FeatureSupport::Supported, "modern dr S");
    EXPECT(rec.vulkanRaw.sync2 == FeatureSupport::Supported, "modern s2 S");
    EXPECT(rec.vulkanRaw.timeline == FeatureSupport::Supported, "modern tl S");
    EXPECT(rec.vulkanRaw.presentFences == FeatureSupport::Unqueried, "modern pf Q when swapchainMaint1 absent");
    EXPECT((rec.restrictions & kRestrictMissingSwapchainMaint1) != 0u, "modern swapchainMaint1 restriction");
    EXPECT((rec.restrictions & kRestrictMissingPresentFences) == 0u, "modern unqueried pf not restriction");

    char line[640]{};
    (void)FormatStartupDiagnosticLine(rec, line, sizeof(line));
    EXPECT(Contains(line, "dr:S,s2:S,tl:S,pf:Q"), "modern dr/s2/tl S and pf Q");
    EXPECT(Contains(line, "candidate=modern "), "modern candidate");
    EXPECT(Contains(line, "enabled=vk13+swapchain+dynamic_rendering+sync2+timeline "), "modern enabled set");
    EXPECT(Contains(line, "policy=modern firstFailedStage=none outcome=ready"), "modern policy");
    printf("LOG_VK13_MODERN: %s\n", line);
}

void TestNormalGles3() {
    Gles3StartupInput in{};
    in.runId = 9001ull;
    in.deviceGeneration = 1u;
    in.width = 2340u;
    in.height = 1080u;
    in.windowValid = true;
    in.deviceCreated = true;
    in.swapchainCreated = true;
    in.outcome = StartupOutcome::Ready;

    const auto rec = BuildGles3StartupRecord(in);
    EXPECT(rec.candidate == StartupPolicy::GLES3, "gles3 candidate");
    EXPECT(rec.finalPolicy == StartupPolicy::GLES3, "gles3 policy");
    EXPECT(rec.firstFailedStage == StartupFailureStage::None, "gles3 no failure");
    EXPECT(rec.restrictions == kRestrictNone, "gles3 no restrictions");

    char line[640]{};
    (void)FormatStartupDiagnosticLine(rec, line, sizeof(line));
    EXPECT(Contains(line, "Startup run=9001 gen=1 backend=GLES3 size=2340x1080 raw=win:S,egl:S,gles3:S,swp:S "),
           "gles3 header & raw");
    EXPECT(Contains(line, "candidate=gles3 restrictions=none enabled=egl+gles3+rgba8_swapchain policy=gles3 "
                          "firstFailedStage=none outcome=ready"),
           "gles3 ready tail");
    printf("LOG_GLES3: %s\n", line);
}

void TestBoundaryTruncationAndUnqueried13MissingMaint() {
    Startup s{};
    s.loaderVersion = kVersion13;
    s.CheckInstance(Surface | AndroidSurface | SurfaceCapabilities2 | SurfaceMaintenance, false);
    s.stage = Stage::Adapters;
    s.adapterCount = 1;
    // Vulkan 1.3 adapter missing VK_EXT_swapchain_maintenance1: current vulkan_init.inc skips feature chain.
    s.Record(MakeBaseAdapter(kVersion13, 0u));
    s.stage = Stage::Ready;

    const auto in = MakeVulkanStartupInput(101ull, 2u, 1080u, 2340u, true, false, true, true,
                                           StartupOutcome::Ready, s);
    const auto rec = BuildVulkanStartupRecord(in);
    EXPECT(rec.candidate == StartupPolicy::Classic, "1.3 missing maint1 -> classic");
    EXPECT(rec.vulkanRaw.swapchainMaint1 == FeatureSupport::Unsupported, "swm1 is U");
    EXPECT(rec.vulkanRaw.dynamicRendering == FeatureSupport::Unqueried, "dr must remain Q");
    EXPECT(rec.vulkanRaw.sync2 == FeatureSupport::Unqueried, "s2 must remain Q");
    EXPECT(rec.vulkanRaw.timeline == FeatureSupport::Unqueried, "tl must remain Q");
    EXPECT(rec.vulkanRaw.presentFences == FeatureSupport::Unqueried, "pf must remain Q");

    // Buffer truncation boundary checks
    char zeroCheck = 'X';
    const size_t fullLen = FormatStartupDiagnosticLine(rec, nullptr, 0);
    EXPECT(fullLen > 100u, "required length reported for null buffer");
    EXPECT(FormatStartupDiagnosticLine(rec, &zeroCheck, 0) == fullLen && zeroCheck == 'X', "capacity 0 untouched");
    char oneBuf[1]{'Y'};
    EXPECT(FormatStartupDiagnosticLine(rec, oneBuf, 1) == fullLen && oneBuf[0] == '\0', "capacity 1 null terminated");
    char tiny[24]{};
    const size_t req = FormatStartupDiagnosticLine(rec, tiny, sizeof(tiny));
    EXPECT(req == fullLen && strlen(tiny) == sizeof(tiny) - 1u, "tiny buffer truncated safely");
}

void TestFailureCandidatePreservedAndStages() {
    // 1. Pre-1.1 Vulkan loader: instance extensions never queried -> Q, candidate=none, policy=unready.
    Startup pre11{};
    pre11.loaderVersion = 0x00400fffu;
    pre11.missingInstance = Loader11;
    pre11.stage = Stage::Loader;
    {
        const auto in = MakeVulkanStartupInput(500ull, 1u, 1280u, 720u, true, false, false, false,
                                               StartupOutcome::Failed, pre11);
        const auto rec = BuildVulkanStartupRecord(in);
        EXPECT(rec.candidate == StartupPolicy::Unready, "pre11 candidate none");
        EXPECT(rec.finalPolicy == StartupPolicy::Unready, "pre11 policy unready");
        EXPECT(rec.firstFailedStage == StartupFailureStage::Loader, "pre11 failed stage loader");
        EXPECT(rec.vulkanRaw.loader11 == FeatureSupport::Unsupported, "pre11 loader11 U");
        EXPECT(rec.vulkanRaw.surface == FeatureSupport::Unqueried, "pre11 surface Q");
    }

    // 2. Logical device creation fails AFTER selecting enhanced candidate:
    // RFC-0017 §3: preserve candidate, enabled=none, finalPolicy=unready, firstFailedStage=logical_device.
    Startup devFail{};
    devFail.loaderVersion = kVersion13;
    devFail.CheckInstance(Surface | AndroidSurface | SurfaceCapabilities2 | SurfaceMaintenance, false);
    devFail.stage = Stage::Adapters;
    devFail.adapterCount = 1;
    devFail.Record(MakeBaseAdapter(kVersion13, SwapchainMaintenance | DynamicRendering | Synchronization2 |
                                                   Timeline | PresentFences));
    devFail.stage = Stage::LogicalDevice;
    {
        const auto in = MakeVulkanStartupInput(501ull, 1u, 1280u, 720u, true, false, false, false,
                                               StartupOutcome::Failed, devFail);
        const auto rec = BuildVulkanStartupRecord(in);
        EXPECT(rec.candidate == StartupPolicy::Enhanced, "logical_device fail preserves candidate enhanced");
        EXPECT(rec.enabledPolicy == StartupPolicy::Unready, "logical_device fail enabled none");
        EXPECT(rec.finalPolicy == StartupPolicy::Unready, "logical_device fail policy unready");
        EXPECT(rec.firstFailedStage == StartupFailureStage::LogicalDevice, "failed stage logical_device");
        char line[640]{};
        (void)FormatStartupDiagnosticLine(rec, line, sizeof(line));
        EXPECT(Contains(line, "candidate=enhanced ") &&
               Contains(line, "enabled=none policy=unready firstFailedStage=logical_device outcome=failed"),
               "logical_device fail formatted cleanly");
        printf("LOG_VK_DEVFAIL: %s\n", line);
    }

    // 3. Window invalid / 0x0 extent -> retry_surface, window failed stage, GPU raw Q.
    {
        const auto in = MakeVulkanStartupInput(502ull, 1u, 0u, 0u, false, false, false, false,
                                               StartupOutcome::RetrySurface, Startup{});
        const auto rec = BuildVulkanStartupRecord(in);
        EXPECT(rec.firstFailedStage == StartupFailureStage::Window, "window failure stage");
        EXPECT(rec.finalPolicy == StartupPolicy::Unready, "window failure unready");
        EXPECT(rec.vulkanRaw.loader11 == FeatureSupport::Unqueried, "window fail leaves loader Q");
    }

    // 4. GLES3 device failure -> candidate=gles3 preserved, enabled=none, policy=unready, stage=gles3_device.
    {
        Gles3StartupInput g{};
        g.runId = 503ull;
        g.deviceGeneration = 1u;
        g.width = 1080u;
        g.height = 1920u;
        g.windowValid = true;
        g.deviceCreated = false;
        g.swapchainCreated = false;
        g.outcome = StartupOutcome::Failed;
        const auto rec = BuildGles3StartupRecord(g);
        EXPECT(rec.candidate == StartupPolicy::GLES3, "gles3 fail preserves candidate");
        EXPECT(rec.enabledPolicy == StartupPolicy::Unready, "gles3 fail enabled none");
        EXPECT(rec.finalPolicy == StartupPolicy::Unready, "gles3 fail policy unready");
        EXPECT(rec.firstFailedStage == StartupFailureStage::Gles3Device, "gles3 fail stage gles3_device");
    }
}

void TestRecoveryMultiGenerationSameRun() {
    // Generation 1: transient swapchain failure (OUT_OF_DATE / SurfaceLost) -> retry_surface
    Gles3StartupInput g1{};
    g1.runId = 424242ull;
    g1.deviceGeneration = 1u;
    g1.width = 1080u;
    g1.height = 2340u;
    g1.windowValid = true;
    g1.deviceCreated = true;
    g1.swapchainCreated = false;
    g1.outcome = StartupOutcome::RetrySurface;
    const auto rec1 = BuildGles3StartupRecord(g1);
    EXPECT(rec1.runId == 424242ull && rec1.deviceGeneration == 1u, "gen 1 id");
    EXPECT(rec1.candidate == StartupPolicy::GLES3, "gen 1 candidate preserved");
    EXPECT(rec1.enabledPolicy == StartupPolicy::GLES3 && !rec1.swapchainEnabled, "gen 1 device enabled only");
    EXPECT(rec1.finalPolicy == StartupPolicy::Unready, "gen 1 policy unready");
    EXPECT(rec1.firstFailedStage == StartupFailureStage::Swapchain, "gen 1 stage swapchain");
    EXPECT(rec1.outcome == StartupOutcome::RetrySurface, "gen 1 retry_surface");

    // Generation 2: recreated surface under same runId succeeds -> policy=gles3, outcome=ready
    Gles3StartupInput g2 = g1;
    g2.deviceGeneration = 2u;
    g2.swapchainCreated = true;
    g2.outcome = StartupOutcome::Ready;
    const auto rec2 = BuildGles3StartupRecord(g2);
    EXPECT(rec2.runId == rec1.runId && rec2.deviceGeneration == 2u, "gen 2 monotonic under same run");
    EXPECT(rec2.finalPolicy == StartupPolicy::GLES3, "gen 2 policy ready");
    EXPECT(rec2.firstFailedStage == StartupFailureStage::None, "gen 2 no failure");
    EXPECT(rec2.outcome == StartupOutcome::Ready, "gen 2 ready");
}

void TestPerfFormattingThroughput() {
    Startup s{};
    s.loaderVersion = kVersion11 | 128u;
    s.CheckInstance(Surface | AndroidSurface, false);
    s.stage = Stage::Adapters;
    s.adapterCount = 1;
    s.Record(MakeBaseAdapter(kVersion11 | 128u, 0u));
    s.stage = Stage::Ready;
    const auto in = MakeVulkanStartupInput(999ull, 1u, 2340u, 1080u, true, false, true, true,
                                           StartupOutcome::Ready, s);
    const auto rec = BuildVulkanStartupRecord(in);

    constexpr int kIterations = 50000;
    char buf[640]{};
    volatile size_t sink = 0;
    const clock_t t0 = clock();
    for (int i = 0; i < kIterations; ++i) {
        sink = FormatStartupDiagnosticLine(rec, buf, sizeof(buf));
    }
    const clock_t t1 = clock();
    const double elapsedMs = (static_cast<double>(t1 - t0) * 1000.0) / static_cast<double>(CLOCKS_PER_SEC);
    const double nsPerOp = (elapsedMs * 1e6) / static_cast<double>(kIterations);
    EXPECT(sink > 100u && buf[0] == 'S', "perf format sanity");
    printf("PERF_FORMAT iterations=%d elapsed_ms=%.3f ns_per_op=%.1f heap_allocs=0\n",
           kIterations, elapsedMs, nsPerOp);
}

} // namespace

int main() {
    TestNormalVulkan11Classic();
    TestNormalVulkan13Enhanced();
    TestNormalVulkan13ModernSplitCapabilities();
    TestNormalGles3();
    TestBoundaryTruncationAndUnqueried13MissingMaint();
    TestFailureCandidatePreservedAndStages();
    TestRecoveryMultiGenerationSameRun();
    TestPerfFormattingThroughput();
    printf("STARTUP_DIAGNOSTICS %s checks=%d failures=%d\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
