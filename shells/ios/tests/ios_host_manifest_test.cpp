// Portable C++20 host contract tests for shells/ios/ios_host_manifest.hpp (Wave 6).
// Strictly zero-STL (ADR-0012), zero-ObjC++: compiles on Windows/Linux/macOS with
// /std:c++20 /W4 /WX /EHs-c- /GR- (HOST CONTRACT ONLY; Xcode 27 & physical iPhone
// verification remain MAC-HANDOFF-REQUIRED).

#include "ios_host_manifest.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace {

using namespace nova;
using namespace nova::ios_host;

int gChecks = 0;
int gFailures = 0;

void Expect(bool cond, const char* label, int line) noexcept {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "[FAIL] line %d: %s\n", line, label);
    }
}

#define EXPECT(cond, label) Expect((cond), (label), __LINE__)

bool Contains(const char* haystack, const char* needle) noexcept {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

uint64_t MonotonicNowNs() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER freq{};
    LARGE_INTEGER counter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    if (freq.QuadPart <= 0) return 0u;
    const uint64_t secs = static_cast<uint64_t>(counter.QuadPart / freq.QuadPart);
    const uint64_t rem = static_cast<uint64_t>(counter.QuadPart % freq.QuadPart);
    return secs * 1000000000ull + (rem * 1000000000ull) / static_cast<uint64_t>(freq.QuadPart);
#else
    struct timespec ts {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
    }
    return 0u;
#endif
}

void TestWorkerThreadsParsingAndClamping() noexcept {
    // 1. Default policy when omitted or runtime == null.
    {
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifest(StringView("{\"schemaVersion\":1}"), cfg, kIosDefaultWorkerThreads, 6u);
        EXPECT(r.IsOk() && cfg.IsOk(), "omitted runtime block succeeds");
        EXPECT(!cfg.workers.hasRuntimeBlock && !cfg.workers.hasWorkerThreads, "omitted worker flags false");
        EXPECT(cfg.workers.requestedPolicy == 2 && cfg.workers.effectiveWorkers == 2u && !cfg.workers.clampedForPlatform,
               "hw=6 default policy 2 -> 2 unclamped");
    }
    {
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifest(StringView("{\"runtime\":null}"), cfg, kIosDefaultWorkerThreads, 4u);
        EXPECT(r.IsOk() && cfg.IsOk(), "null runtime block succeeds");
        EXPECT(!cfg.workers.hasRuntimeBlock && cfg.workers.effectiveWorkers == 2u, "null runtime keeps default");
    }

    // 2. Exact integer policies 0..8 clamped safely to [0, min(hw-1, 8)].
    for (int32_t w = 0; w <= 8; ++w) {
        char js[128]{};
        snprintf(js, sizeof(js), "{\"runtime\":{\"workerThreads\":%d}}", static_cast<int>(w));
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifest(StringView(js), cfg, kIosDefaultWorkerThreads, 4u);
        EXPECT(r.IsOk() && cfg.IsOk(), "valid workerThreads 0..8 parses");
        EXPECT(cfg.workers.hasRuntimeBlock && cfg.workers.hasWorkerThreads, "workerThreads flags true");
        EXPECT(cfg.workers.requestedPolicy == w, "requested policy preserved");
        const uint32_t expectedEff = (w == 0) ? 0u : (static_cast<uint32_t>(w) > 3u ? 3u : static_cast<uint32_t>(w));
        EXPECT(cfg.workers.effectiveWorkers == expectedEff, "hw=4 clamps to min(req, 3)");
        EXPECT(cfg.workers.clampedForPlatform == (w > 3), "clamped flag accurate");
    }

    // 3. "auto" policy across hardware concurrency boundaries (0, 1, 2, 6, 16).
    {
        IosHostManifestConfig cfg16{};
        EXPECT(ParseIosHostManifest(StringView("{\"runtime\":{\"workerThreads\":\"auto\"}}"), cfg16, 2, 16u).IsOk(),
               "auto policy on 16 cores");
        EXPECT(cfg16.workers.requestedPolicy == kIosWorkerPolicyAuto, "auto sentinel -1");
        EXPECT(cfg16.workers.effectiveWorkers == 8u && cfg16.workers.clampedForPlatform, "hw=16 auto clamps to 8");

        IosHostManifestConfig cfg6{};
        EXPECT(ParseIosHostManifest(StringView("{\"runtime\":{\"workerThreads\":\"auto\"}}"), cfg6, 2, 6u).IsOk(),
               "auto policy on 6-core iPhone");
        EXPECT(cfg6.workers.effectiveWorkers == 5u && !cfg6.workers.clampedForPlatform, "hw=6 auto -> 5 unclamped");

        IosWorkerThreadConfig single{};
        EXPECT(ResolveIosWorkerPolicy(kIosWorkerPolicyAuto, 1u, single), "hw=1 auto resolves");
        EXPECT(single.effectiveWorkers == 0u && single.clampedForPlatform, "hw=1 auto -> 0 clamped");

        IosWorkerThreadConfig zeroHw{};
        EXPECT(ResolveIosWorkerPolicy(2, 0u, zeroHw), "hw=0 explicit resolves");
        EXPECT(zeroHw.effectiveWorkers == 0u && zeroHw.clampedForPlatform, "hw=0 clamps to 0");
    }

    // 4. Reject invalid workerThreads fail-closed.
    const char* badWorkers[] = {
        "{\"runtime\":{\"workerThreads\":-1}}",
        "{\"runtime\":{\"workerThreads\":-2}}",
        "{\"runtime\":{\"workerThreads\":9}}",
        "{\"runtime\":{\"workerThreads\":100}}",
        "{\"runtime\":{\"workerThreads\":01}}",
        "{\"runtime\":{\"workerThreads\":2.0}}",
        "{\"runtime\":{\"workerThreads\":2.5}}",
        "{\"runtime\":{\"workerThreads\":1e1}}",
        "{\"runtime\":{\"workerThreads\":true}}",
        "{\"runtime\":{\"workerThreads\":false}}",
        "{\"runtime\":{\"workerThreads\":null}}",
        "{\"runtime\":{\"workerThreads\":\"manual\"}}",
        "{\"runtime\":{\"workerThreads\":\"AUTO\"}}",
        "{\"runtime\":{\"workerThreads\":\"\"}}",
        "{\"runtime\":{\"workerThreads\":[]}}",
        "{\"runtime\":{\"workerThreads\":{}}}",
        "{\"runtime\":42}",
        "{\"runtime\":{\"workerThreads\":2,\"workerThreads\":4}}",
    };
    for (const char* bad : badWorkers) {
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifest(StringView(bad), cfg, 2, 6u);
        EXPECT(r.IsErr() && !cfg.IsOk() && !cfg.workers.valid, "invalid workerThreads rejected");
    }
}

void TestUiThemeAndThemesJsonValidation() noexcept {
    const char* goodIds[] = {"default", "nova-dark", "amber_rpg.v2", "Theme01", "a"};
    for (const char* id : goodIds) {
        EXPECT(ValidateIosUiThemeId(id, strlen(id)), "valid theme id");
    }
    const char* badIds[] = {"", "../evil", "a..b", "-bad", "_bad", ".bad", "dark/theme", "dark\\theme", "a b"};
    for (const char* id : badIds) {
        EXPECT(!ValidateIosUiThemeId(id, strlen(id)), "invalid theme id rejected");
    }
    char tooLong[70]{};
    memset(tooLong, 'a', 64u);
    EXPECT(!ValidateIosUiThemeId(tooLong, 64u), "64-byte theme id rejected");

    // Combined manifest + ui/themes.json document validation.
    {
        const char* manifestJs =
            "{\"runtime\":{\"workerThreads\":4},"
            "\"ui\":{\"defaultTheme\":\"nova-dark\",\"themesJson\":\"ui/themes.json\"},"
            "\"runtime2d\":{\"uiThemesJson\":\"ui/themes.json\"}}";
        const char* themesJs =
            "{\"defaultTheme\":\"default\","
            "\"themes\":["
            "  {\"id\":\"default\",\"stylesheet\":\"ui/themes/default.rcss\"},"
            "  {\"id\":\"nova-dark\",\"stylesheet\":\"ui/themes/nova-dark.rcss\",\"tokensPath\":\"ui/tokens/dark.json\"}"
            "]}";
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifestWithThemes(StringView(manifestJs), StringView(themesJs), cfg, 2, 6u);
        EXPECT(r.IsOk() && cfg.IsOk(), "manifest + ui/themes.json valid");
        EXPECT(cfg.uiTheme.hasUiBlock && cfg.uiTheme.hasDefaultTheme && cfg.uiTheme.hasThemesJson, "ui flags set");
        EXPECT(cfg.uiTheme.themesJsonValidated && cfg.uiTheme.validatedThemeCount == 2u, "2 themes validated");
        EXPECT(strcmp(cfg.uiTheme.defaultTheme, "nova-dark") == 0, "manifest defaultTheme preserved");
        EXPECT(strcmp(cfg.uiTheme.themesJsonPath, "ui/themes.json") == 0, "themesJson path preserved");

        StringView uiSlice{};
        EXPECT(ExtractIosManifestUiObjectSlice(StringView(manifestJs), uiSlice), "extract ui slice ok");
        EXPECT(!uiSlice.IsEmpty() && uiSlice.Data()[0] == '{', "ui slice begins with '{'");
    }

    // ui/themes.json adopts file defaultTheme when manifest omits ui.defaultTheme.
    {
        const char* manifestJs = "{\"ui\":{\"themesJson\":\"ui/themes.json\"}}";
        const char* themesJs = "{\"defaultTheme\":\"amber_rpg\",\"themes\":[{\"id\":\"amber_rpg\",\"rcss\":\"ui/amber.rcss\"}]}";
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifestWithThemes(StringView(manifestJs), StringView(themesJs), cfg, 2, 6u);
        EXPECT(r.IsOk() && cfg.uiTheme.hasDefaultTheme && strcmp(cfg.uiTheme.defaultTheme, "amber_rpg") == 0,
               "themes.json defaultTheme adopted");
    }

    // Inline ui.themes validation (valid & invalid relative stylesheet path).
    {
        const char* inlineGood =
            "{\"ui\":{\"defaultTheme\":\"hud\",\"themes\":[{\"id\":\"hud\",\"stylesheet\":\"ui/hud.rcss\"}]}}";
        IosHostManifestConfig cfg{};
        EXPECT(ParseIosHostManifest(StringView(inlineGood), cfg, 2, 6u).IsOk() && cfg.uiTheme.hasInlineThemes,
               "valid inline ui.themes accepted");

        const char* inlineBadPath =
            "{\"ui\":{\"defaultTheme\":\"hud\",\"themes\":[{\"id\":\"hud\",\"stylesheet\":\"../escape.rcss\"}]}}";
        IosHostManifestConfig badCfg{};
        const auto r = ParseIosHostManifest(StringView(inlineBadPath), badCfg, 2, 6u);
        EXPECT(r.IsErr() && badCfg.status == IosManifestStatus::InvalidThemesJsonPath && !badCfg.uiTheme.valid,
               "traversal path in inline ui.themes rejected");
    }

    // Default theme missing from ui/themes.json rejected fail-closed.
    {
        const char* manifestJs = "{\"ui\":{\"defaultTheme\":\"missing-theme\",\"themesJson\":\"ui/themes.json\"}}";
        const char* themesJs = "{\"themes\":[{\"id\":\"default\",\"stylesheet\":\"ui/default.rcss\"}]}";
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifestWithThemes(StringView(manifestJs), StringView(themesJs), cfg, 2, 6u);
        EXPECT(r.IsErr() && cfg.status == IosManifestStatus::DefaultThemeNotFoundInThemesJson &&
                   r.Code() == ErrorCode::IncompatibleContent && !cfg.uiTheme.valid,
               "missing defaultTheme in ui/themes.json rejected");
    }

    // Invalid ui manifests & conflicting themesJson paths rejected.
    const char* badUiCases[] = {
        "{\"ui\":{\"defaultTheme\":\"\"}}",
        "{\"ui\":{\"defaultTheme\":\"../evil\"}}",
        "{\"ui\":{\"defaultTheme\":\"a..b\"}}",
        "{\"ui\":{\"defaultTheme\":\"-bad\"}}",
        "{\"ui\":{\"defaultTheme\":42}}",
        "{\"ui\":{\"themesJson\":\"../secrets.json\"}}",
        "{\"ui\":{\"themesJson\":\"/etc/passwd\"}}",
        "{\"ui\":{\"themesJson\":\"C:/themes.json\"}}",
        "{\"ui\":{\"themesJson\":\"ui\\\\themes.json\"}}",
        "{\"ui\":{\"themes\":\"not-array\"}}",
        "{\"ui\":123}",
        "{\"ui\":{\"themesJson\":\"ui/a.json\"},\"runtime2d\":{\"uiThemesJson\":\"ui/b.json\"}}",
    };
    for (const char* bad : badUiCases) {
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifest(StringView(bad), cfg, 2, 6u);
        EXPECT(r.IsErr() && !cfg.IsOk() && !cfg.uiTheme.valid, "invalid ui manifest rejected");
    }

    // Invalid ui/themes.json documents rejected.
    const char* badThemesDocs[] = {
        "",
        "{}",
        "{\"themes\":\"not-array\"}",
        "{\"themes\":[{\"id\":\"../bad\"}]}",
        "{\"themes\":[{\"id\":\"dup\"},{\"id\":\"dup\"}]}",
        "{\"themes\":[{\"id\":\"ok\",\"stylesheet\":\"/abs/a.rcss\"}]}",
        "{\"themes\":[{\"id\":\"ok\",\"path\":\"ui/../escape.rcss\"}]}",
        "{\"defaultTheme\":\"-bad\",\"themes\":[{\"id\":\"ok\"}]}",
    };
    for (const char* doc : badThemesDocs) {
        IosHostManifestConfig cfg{};
        EXPECT(ParseIosHostManifest(StringView("{\"ui\":{\"themesJson\":\"ui/themes.json\"}}"), cfg, 2, 6u).IsOk(),
               "base manifest parses");
        const auto r = ValidateIosThemesJsonDocument(StringView(doc), cfg);
        EXPECT(r.IsErr() && !cfg.uiTheme.valid && !cfg.IsOk(), "bad ui/themes.json rejected");
    }
}

void TestStaticOnlyPluginPolicyAndAppStoreCompliance() noexcept {
    // 1. Dynamic library extension detector check.
    EXPECT(HasForbiddenIosDynamicLibraryExtension("plugins/libfoo.dylib", 20u), "detect .dylib");
    EXPECT(HasForbiddenIosDynamicLibraryExtension("plugins/libfoo.DYLIB", 20u), "detect .DYLIB");
    EXPECT(HasForbiddenIosDynamicLibraryExtension("plugins/libfoo.so", 17u), "detect .so");
    EXPECT(HasForbiddenIosDynamicLibraryExtension("plugins/libfoo.so.1", 19u), "detect .so.1");
    EXPECT(HasForbiddenIosDynamicLibraryExtension("plugins/foo.dll", 15u), "detect .dll");
    EXPECT(HasForbiddenIosDynamicLibraryExtension("Plugins/Foo.framework/Foo", 25u), "detect .framework");
    EXPECT(!HasForbiddenIosDynamicLibraryExtension("ui/themes.json", 14u), "allow json");

    // 2. Reject ALL dynamic runtime plugin attempts fail-closed with ErrorCode::UnsupportedPlatform!
    const char* forbiddenDynamicCases[] = {
        "{\"plugins\":[{\"id\":\"ext_dylib\",\"path\":\"plugins/libext.dylib\"}]}",
        "{\"plugins\":[{\"id\":\"ext_dylib_upper\",\"path\":\"plugins/libext.DYLIB\"}]}",
        "{\"plugins\":[{\"id\":\"ext_so\",\"path\":\"plugins/libext.so\"}]}",
        "{\"plugins\":[{\"id\":\"ext_so_ver\",\"path\":\"plugins/libext.so.1\"}]}",
        "{\"plugins\":[{\"id\":\"ext_dll\",\"path\":\"plugins/ext.dll\"}]}",
        "{\"plugins\":[{\"id\":\"ext_fw\",\"path\":\"Frameworks/Ext.framework/Ext\"}]}",
        "{\"plugins\":[{\"id\":\"ext_any_path\",\"path\":\"plugins/ext_bin\"}]}",
        "{\"plugins\":[{\"id\":\"ext_libpath\",\"libraryPath\":\"plugins/libext.dylib\"}]}",
        "{\"plugins\":[{\"id\":\"ext_lib\",\"library\":\"libext.so\"}]}",
        "{\"plugins\":[{\"id\":\"ext_shared\",\"sharedLibrary\":\"ext.dll\"}]}",
        "{\"plugins\":[{\"id\":\"ext_dyn_link\",\"linkage\":\"dynamic\"}]}",
        "{\"plugins\":[{\"id\":\"ext_dyn_mode\",\"mode\":\"dynamic\"}]}",
        "{\"plugins\":[{\"id\":\"ext_shared_mode\",\"linkage\":\"shared\"}]}",
        "{\"plugins\":[{\"id\":\"ext_static_false\",\"static\":false}]}",
    };
    for (const char* bad : forbiddenDynamicCases) {
        IosHostManifestConfig cfg{};
        const auto r = ParseIosHostManifest(StringView(bad), cfg, 2, 6u);
        EXPECT(r.IsErr(), "dynamic plugin rejected on iOS");
        EXPECT(r.Code() == ErrorCode::UnsupportedPlatform, "dynamic plugin returns ErrorCode::UnsupportedPlatform");
        EXPECT(cfg.status == IosManifestStatus::DynamicPluginUnsupported, "status is DynamicPluginUnsupported");
        EXPECT(cfg.plugins.dynamicPluginRejected && !cfg.plugins.valid && !cfg.IsOk(),
               "dynamicPluginRejected latched fail-closed");
    }

    // 3. Accept valid static built-in plugin declarations with safe ID/symbol/ABI/capabilities metadata.
    {
        const char* validStatic =
            "{\"runtime\":{\"workerThreads\":\"auto\"},"
            "\"ui\":{\"defaultTheme\":\"nova-dark\",\"themesJson\":\"ui/themes.json\"},"
            "\"plugins\":["
            "  {\"id\":\"nova.audio.builtin\",\"linkage\":\"static\",\"static\":true,"
            "   \"symbol\":\"nova_builtin_audio_entry\",\"abiMajor\":1,\"abiMinor\":0,"
            "   \"minAbiMinor\":0,\"maxAbiMinor\":0,\"requiredCapabilities\":5},"
            "  {\"id\":\"nova.physics_2d\",\"mode\":\"builtin\",\"abiMajor\":1}"
            "]}";
        IosHostManifestConfig cfg1{};
        IosHostManifestConfig cfg2{};
        const auto r1 = ParseIosHostManifest(StringView(validStatic), cfg1, 2, 6u);
        const auto r2 = ParseIosHostManifest(StringView(validStatic), cfg2, 2, 6u);
        EXPECT(r1.IsOk() && cfg1.IsOk() && r2.IsOk(), "valid static built-in plugins accepted");
        EXPECT(cfg1.plugins.present && cfg1.plugins.valid && !cfg1.plugins.dynamicPluginRejected,
               "static plugin manifest valid");
        EXPECT(cfg1.plugins.count == 2u, "2 static plugins declared");
        EXPECT(strcmp(cfg1.plugins.entries[0].id, "nova.audio.builtin") == 0, "entry 0 id");
        EXPECT(strcmp(cfg1.plugins.entries[0].symbol, "nova_builtin_audio_entry") == 0, "entry 0 symbol");
        EXPECT(cfg1.plugins.entries[0].abiMajor == 1u && cfg1.plugins.entries[0].abiMinor == 0u &&
                   cfg1.plugins.entries[0].requiredCapabilities == 5u,
               "entry 0 abi & caps");
        EXPECT(strcmp(cfg1.plugins.entries[1].id, "nova.physics_2d") == 0 &&
                   cfg1.plugins.entries[1].symbol[0] == '\0' &&
                   cfg1.plugins.entries[1].requiredCapabilities == kIosDefaultPluginCapabilities,
               "entry 1 defaults");
        EXPECT(SameIosHostManifest(cfg1, cfg2), "SameIosHostManifest parity");
        cfg2.plugins.entries[1].requiredCapabilities = 1u;
        EXPECT(!SameIosHostManifest(cfg1, cfg2), "SameIosHostManifest detects drift");
    }

    // 4. Reject invalid static plugin metadata (duplicate ID, bad ABI, bad symbol, bad caps, >16 plugins).
    {
        IosHostManifestConfig cfg{};
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"dup\"},{\"id\":\"dup\"}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::DuplicateKey,
               "duplicate static plugin id -> DuplicateKey");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"a\",\"abiMajor\":2}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::VersionMismatch,
               "abiMajor=2 -> VersionMismatch");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"a\",\"abiMinor\":1}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::VersionMismatch,
               "abiMinor=1 -> VersionMismatch");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"a\",\"minAbiMinor\":2,\"maxAbiMinor\":1}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::VersionMismatch,
               "inverted ABI range -> VersionMismatch");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"a\",\"symbol\":\"123bad\"}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::InvalidArgument,
               "invalid C symbol rejected");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"../bad\"}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::InvalidArgument,
               "unsafe plugin id rejected");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"a\",\"linkage\":\"jit\"}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::InvalidArgument,
               "unknown linkage rejected");
        EXPECT(ParseIosHostManifest(
                   StringView("{\"plugins\":[{\"id\":\"a\",\"requiredCapabilities\":-1}]}"), cfg, 2, 6u)
                   .Code() == ErrorCode::InvalidArgument,
               "negative capabilities rejected");

        // Boundary: 16 static plugins accepted, 17th rejected with OutOfCapacity.
        char sixteen[1024]{};
        size_t pos = static_cast<size_t>(snprintf(sixteen, sizeof(sixteen), "{\"plugins\":["));
        for (uint32_t i = 0u; i < kMaxIosStaticPlugins; ++i) {
            pos += static_cast<size_t>(snprintf(sixteen + pos, sizeof(sixteen) - pos,
                                                "%s{\"id\":\"p%u\"}", i == 0u ? "" : ",", i));
        }
        snprintf(sixteen + pos, sizeof(sixteen) - pos, "]}");
        IosHostManifestConfig ok16{};
        EXPECT(ParseIosHostManifest(StringView(sixteen), ok16, 2, 6u).IsOk() &&
                   ok16.plugins.count == kMaxIosStaticPlugins,
               "16 static plugins boundary accepted");

        char seventeen[1024]{};
        pos = static_cast<size_t>(snprintf(seventeen, sizeof(seventeen), "{\"plugins\":["));
        for (uint32_t i = 0u; i <= kMaxIosStaticPlugins; ++i) {
            pos += static_cast<size_t>(snprintf(seventeen + pos, sizeof(seventeen) - pos,
                                                "%s{\"id\":\"p%u\"}", i == 0u ? "" : ",", i));
        }
        snprintf(seventeen + pos, sizeof(seventeen) - pos, "]}");
        IosHostManifestConfig fail17{};
        EXPECT(ParseIosHostManifest(StringView(seventeen), fail17, 2, 6u).Code() == ErrorCode::OutOfCapacity,
               "17th static plugin rejected with OutOfCapacity");
    }

    // 5. Recovery: reparsing a valid static manifest into a previously failed config clears error latches.
    {
        IosHostManifestConfig cfg{};
        EXPECT(ParseIosHostManifest(StringView("{\"plugins\":[{\"id\":\"bad\",\"path\":\"libx.dylib\"}]}"),
                                    cfg, 2, 6u)
                   .Code() == ErrorCode::UnsupportedPlatform,
               "initial dynamic manifest rejected");
        EXPECT(cfg.plugins.dynamicPluginRejected, "dynamicPluginRejected set");
        EXPECT(ParseIosHostManifest(StringView("{\"plugins\":[{\"id\":\"good_static\",\"linkage\":\"static\"}]}"),
                                    cfg, 2, 6u)
                   .IsOk(),
               "recovered static manifest succeeds");
        EXPECT(cfg.IsOk() && !cfg.plugins.dynamicPluginRejected && cfg.plugins.count == 1u,
               "recovery clears dynamicPluginRejected latch");
    }
}

void TestDiagnosticLineFormattingAndPerf() noexcept {
    const char* manifestJs =
        "{\"runtime\":{\"workerThreads\":\"auto\"},"
        "\"ui\":{\"defaultTheme\":\"nova-dark\",\"themesJson\":\"ui/themes.json\"},"
        "\"plugins\":[{\"id\":\"nova.audio\",\"linkage\":\"static\"},{\"id\":\"nova.net\",\"mode\":\"builtin\"}]}";
    const char* themesJs =
        "{\"themes\":[{\"id\":\"nova-dark\",\"stylesheet\":\"ui/themes/nova-dark.rcss\"}]}";

    IosHostManifestConfig cfg{};
    EXPECT(ParseIosHostManifestWithThemes(StringView(manifestJs), StringView(themesJs), cfg, 2, 6u).IsOk(),
           "parse for diagnostic formatting");
    const IosHostManifestDiagnostics diag = BuildIosHostManifestDiagnostics(cfg, /*uiThemeMounted=*/true, 2u);

    char line[512]{};
    const size_t n = FormatIosHostManifestDiagnosticLine(diag, line, sizeof(line));
    EXPECT(n > 60u && n < sizeof(line), "diagnostic line fits");
    EXPECT(Contains(line, "IosHostManifest parsed=1 workerPolicy=auto activeWorkers=5 hwConcurrency=6 "),
           "worker fields formatted");
    EXPECT(Contains(line, "workerSource=manifest workerClamped=0 uiTheme=nova-dark uiThemeConfigured=1 uiThemeMounted=1 "),
           "theme fields formatted");
    EXPECT(Contains(line, "themesJson=ui/themes.json pluginPolicy=static_only staticPluginsDeclared=2 "),
           "themesJson & static plugin policy formatted");
    EXPECT(Contains(line, "staticPluginsRegistered=2 dynamicPluginRejected=0 status=ok"),
           "plugin counts & status formatted");
    printf("LOG_IOS_HOST_MANIFEST: %s\n", line);

    // Truncation boundaries (nullptr/0, cap=0 sentinel, cap=1 NUL, cap=28).
    char sentinel = 'Z';
    EXPECT(FormatIosHostManifestDiagnosticLine(diag, nullptr, 0u) == n, "null buffer returns exact length");
    EXPECT(FormatIosHostManifestDiagnosticLine(diag, &sentinel, 0u) == n && sentinel == 'Z', "cap=0 leaves buffer untouched");
    char one[1]{'Q'};
    EXPECT(FormatIosHostManifestDiagnosticLine(diag, one, 1u) == n && one[0] == '\0', "cap=1 null-terminated");
    char tiny[28]{};
    EXPECT(FormatIosHostManifestDiagnosticLine(diag, tiny, sizeof(tiny)) == n && strlen(tiny) == 27u,
           "cap=28 safely truncated");

    // Failed dynamic plugin diagnostic line.
    IosHostManifestConfig badCfg{};
    (void)ParseIosHostManifest(StringView("{\"plugins\":[{\"id\":\"bad\",\"path\":\"libevil.dylib\"}]}"),
                               badCfg, 2, 6u);
    const IosHostManifestDiagnostics badDiag = BuildIosHostManifestDiagnostics(badCfg, false, 0u);
    char badLine[512]{};
    (void)FormatIosHostManifestDiagnosticLine(badDiag, badLine, sizeof(badLine));
    EXPECT(Contains(badLine, "parsed=0") &&
               Contains(badLine, "pluginPolicy=static_only") &&
               Contains(badLine, "dynamicPluginRejected=1") &&
               Contains(badLine, "status=dynamic_plugin_unsupported"),
           "failed dynamic plugin diagnostic formatted accurately");

    // Real host perf timing (5000 parses + theme checks + diagnostic formatting, 0 heap allocs).
    constexpr uint32_t kIters = 5000u;
    volatile uint64_t sink = 0u;
    const uint64_t t0 = MonotonicNowNs();
    for (uint32_t i = 0u; i < kIters; ++i) {
        IosHostManifestConfig iterCfg{};
        (void)ParseIosHostManifestWithThemes(StringView(manifestJs), StringView(themesJs), iterCfg, 2, 6u);
        const auto d = BuildIosHostManifestDiagnostics(iterCfg, true, iterCfg.plugins.count);
        sink += FormatIosHostManifestDiagnosticLine(d, line, sizeof(line));
    }
    const uint64_t t1 = MonotonicNowNs();
    const double nsPerOp = static_cast<double>(t1 - t0) / static_cast<double>(kIters);
    EXPECT(sink > 0u, "perf loop executed");
    printf("IOS_HOST_MANIFEST_PERF: %.2f ns/op (%u iters, sizeof(IosHostManifestConfig)=%zu, heap_allocs=0)\n",
           nsPerOp, kIters, sizeof(IosHostManifestConfig));
}

} // namespace

int main() {
    TestWorkerThreadsParsingAndClamping();
    TestUiThemeAndThemesJsonValidation();
    TestStaticOnlyPluginPolicyAndAppStoreCompliance();
    TestDiagnosticLineFormattingAndPerf();
    printf("IOS_HOST_MANIFEST %s checks=%d failures=%d (HOST CONTRACT ONLY)\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
