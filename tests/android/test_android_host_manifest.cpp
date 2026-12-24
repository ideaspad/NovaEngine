// Portable C++20 contract & live Wave 3 extension-loader verification for Android native host manifest parity.
// Strictly zero-STL (ADR-0012): compiles on Windows/Linux/macOS with /std:c++20 /W4 /WX /EHs-c- /GR-.

#define NOVA_ANDROID_WITH_EXTENSION_LOADER 1
#include "startup_diagnostics.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

using namespace nova::android_game;

int gChecks = 0;
int gFailures = 0;

void Expect(bool cond, const char* msg, int line) noexcept {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "FAIL line %d: %s\n", line, msg);
    }
}

#define EXPECT(cond, msg) Expect((cond), (msg), __LINE__)

bool Contains(const char* haystack, const char* needle) noexcept {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

void DigestToHexLower(const AndroidPluginSha256& d, char out[65]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < kAndroidPluginSha256Bytes; ++i) {
        out[i * 2u] = kHex[(d.bytes[i] >> 4u) & 0xFu];
        out[i * 2u + 1u] = kHex[d.bytes[i] & 0xFu];
    }
    out[64] = '\0';
}

void TestWorkerThreadsParsingAndResolution() {
    // 1. Default when omitted or runtime=null.
    {
        AndroidHostManifest m{};
        const char* js = "{\"schemaVersion\":1}";
        const auto r = ParseAndroidHostManifest(js, strlen(js), m, kAndroidDefaultWorkerThreads, 8u);
        EXPECT(r.IsOk(), "omitted runtime block ok");
        EXPECT(!m.workers.hasRuntimeBlock && !m.workers.hasWorkerThreads, "omitted flags false");
        EXPECT(m.workers.requestedPolicy == 2, "default policy 2");
        EXPECT(m.workers.effectiveWorkers == 2u && !m.workers.clampedForPlatform, "hw=8 effective=2");
    }
    {
        AndroidHostManifest m{};
        const char* js = "{\"runtime\":null}";
        const auto r = ParseAndroidHostManifest(js, strlen(js), m, kAndroidDefaultWorkerThreads, 4u);
        EXPECT(r.IsOk(), "null runtime block ok");
        EXPECT(!m.workers.hasRuntimeBlock && !m.workers.hasWorkerThreads, "null runtime flags false");
        EXPECT(m.workers.effectiveWorkers == 2u, "hw=4 effective=2");
    }
    // 2. Valid integers 0..8 and "auto" with platform clamping.
    for (int32_t w = 0; w <= 8; ++w) {
        char js[128]{};
        snprintf(js, sizeof(js), "{\"runtime\":{\"workerThreads\":%d}}", static_cast<int>(w));
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(js, strlen(js), m, kAndroidDefaultWorkerThreads, 4u);
        EXPECT(r.IsOk(), "valid workerThreads 0..8");
        EXPECT(m.workers.hasRuntimeBlock && m.workers.hasWorkerThreads, "workerThreads present");
        EXPECT(m.workers.requestedPolicy == w, "requested policy matches");
        const uint32_t expectedEff = (w == 0) ? 0u : (static_cast<uint32_t>(w) > 3u ? 3u : static_cast<uint32_t>(w));
        EXPECT(m.workers.effectiveWorkers == expectedEff, "hw=4 clamp check");
        EXPECT(m.workers.clampedForPlatform == (w > 3), "clamped flag check");
    }
    {
        AndroidHostManifest m{};
        const char* js = "{\"runtime\":{\"workerThreads\":\"auto\"}}";
        const auto r = ParseAndroidHostManifest(js, strlen(js), m, kAndroidDefaultWorkerThreads, 16u);
        EXPECT(r.IsOk(), "auto policy ok");
        EXPECT(m.workers.requestedPolicy == kAndroidWorkerPolicyAuto, "auto sentinel -1");
        EXPECT(m.workers.effectiveWorkers == 8u && m.workers.clampedForPlatform, "hw=16 auto clamps to 8");

        AndroidWorkerThreadManifest singleCore{};
        EXPECT(ResolveAndroidWorkerPolicy(kAndroidWorkerPolicyAuto, 1u, singleCore), "single core auto resolves");
        EXPECT(singleCore.effectiveWorkers == 0u && singleCore.clampedForPlatform, "hw=1 auto -> 0 clamped");
    }
    // 3. Reject invalid workerThreads values fail-closed.
    const char* badWorkerCases[] = {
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
    for (const char* bad : badWorkerCases) {
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(bad, strlen(bad), m, kAndroidDefaultWorkerThreads, 8u);
        EXPECT(!r.IsOk(), "bad workerThreads rejected");
    }
}

void TestUiDefaultThemeValidationAndParsing() {
    // Valid IDs.
    const char* goodIds[] = {"default", "nova-dark", "amber_rpg.v2", "Theme01", "a"};
    for (const char* id : goodIds) {
        EXPECT(ValidateAndroidUiThemeId(id, strlen(id)), "valid ui theme id");
    }
    // Rejected IDs.
    const char* badIds[] = {"", "../evil", "a..b", "-bad", "_bad", ".bad", "dark/theme", "dark\\theme", "a b"};
    for (const char* id : badIds) {
        EXPECT(!ValidateAndroidUiThemeId(id, strlen(id)), "invalid ui theme id rejected");
    }
    char tooLong[70]{};
    memset(tooLong, 'a', 64u);
    EXPECT(!ValidateAndroidUiThemeId(tooLong, 64u), "64-byte theme id rejected");

    // Combined ui.defaultTheme + runtime2d.uiThemesJson + inline ui.themes.
    {
        const char* js =
            "{\"ui\":{\"defaultTheme\":\"nova-dark\",\"themes\":[{\"id\":\"nova-dark\"}]},"
            "\"runtime2d\":{\"uiThemesJson\":\"ui/themes.json\"}}";
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(js, strlen(js), m, kAndroidDefaultWorkerThreads, 8u);
        EXPECT(r.IsOk(), "valid ui theme manifest ok");
        EXPECT(m.uiTheme.hasUiBlock && m.uiTheme.hasDefaultTheme, "ui defaultTheme flags");
        EXPECT(m.uiTheme.hasInlineThemes && m.uiTheme.hasThemesJson, "inline & themesJson flags");
        EXPECT(strcmp(m.uiTheme.defaultTheme, "nova-dark") == 0, "defaultTheme string match");
        EXPECT(strcmp(m.uiTheme.themesJsonPath, "ui/themes.json") == 0, "themesJsonPath match");

        const char* uiSlice = nullptr;
        size_t uiLen = 0u;
        EXPECT(ExtractAndroidManifestUiObjectSlice(js, strlen(js), uiSlice, uiLen), "extract ui slice ok");
        EXPECT(uiSlice != nullptr && uiLen > 10u && uiSlice[0] == '{', "ui slice starts with {");
    }

    // Invalid theme configs & conflicting themesJson paths rejected.
    const char* badUiCases[] = {
        "{\"ui\":{\"defaultTheme\":\"\"}}",
        "{\"ui\":{\"defaultTheme\":\"../evil\"}}",
        "{\"ui\":{\"defaultTheme\":\"a..b\"}}",
        "{\"ui\":{\"defaultTheme\":\"-bad\"}}",
        "{\"ui\":{\"defaultTheme\":42}}",
        "{\"ui\":{\"themesJson\":\"../secrets.json\"}}",
        "{\"ui\":{\"themesJson\":\"/etc/passwd\"}}",
        "{\"ui\":{\"themesJson\":\"C:/themes.json\"}}",
        "{\"ui\":{\"themes\":\"not-array\"}}",
        "{\"ui\":123}",
        "{\"ui\":{\"themesJson\":\"ui/a.json\"},\"runtime2d\":{\"uiThemesJson\":\"ui/b.json\"}}",
    };
    for (const char* bad : badUiCases) {
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(bad, strlen(bad), m, kAndroidDefaultWorkerThreads, 8u);
        EXPECT(!r.IsOk(), "invalid ui manifest rejected");
    }
}

void TestPluginManifestSoPathAndDigestValidation() {
    // Valid `.so` relative paths.
    const char* goodSo[] = {
        "libalpha.so",
        "plugins/libalpha_v1.so",
        "plugins/arm64-v8a/libgame_ext.so",
        "a/b/c/mod.v2.so",
    };
    for (const char* p : goodSo) {
        EXPECT(ValidateAndroidPluginRelativeSoPath(p, strlen(p)), "valid relative .so path");
    }

    // Invalid `.so` paths (traversal, absolute, backslash, drive letter, empty segment, non-.so, case).
    const char* badSo[] = {
        "",
        ".so",
        "plugins/.so",
        "../libevil.so",
        "plugins/../libevil.so",
        "./libevil.so",
        "plugins/./libevil.so",
        "/data/local/tmp/libevil.so",
        "\\plugins\\libevil.so",
        "plugins\\libevil.so",
        "C:libevil.so",
        "C:/plugins/libevil.so",
        "plugins//libevil.so",
        "plugins/libevil.so/",
        "plugins/libevil.dll",
        "plugins/libevil.dylib",
        "plugins/libevil.SO",
        "plugins/libevil.so.1",
        "plugins/libevil.so ",
    };
    for (const char* p : badSo) {
        EXPECT(!ValidateAndroidPluginRelativeSoPath(p, strlen(p)), "unsafe or non-.so path rejected");
    }

    // SHA-256 known-answer tests (FIPS 180-4).
    {
        AndroidPluginSha256 d{};
        char hex[65]{};
        ComputeAndroidSha256(nullptr, 0u, d);
        DigestToHexLower(d, hex);
        EXPECT(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0,
               "sha256 empty KAT");

        const uint8_t abc[3] = {'a', 'b', 'c'};
        ComputeAndroidSha256(abc, 3u, d);
        DigestToHexLower(d, hex);
        EXPECT(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0,
               "sha256 abc KAT");

        AndroidPluginSha256 parsed{};
        EXPECT(ParseAndroidSha256Hex(hex, 64u, parsed) && parsed.Equals(d), "parse valid sha256 hex");
        const char* zeros = "0000000000000000000000000000000000000000000000000000000000000000";
        EXPECT(!ParseAndroidSha256Hex(zeros, 64u, parsed), "reject all-zero sha256");
        EXPECT(!ParseAndroidSha256Hex("abcd", 4u, parsed), "reject short sha256");
        const char* nonHex = "g3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
        EXPECT(!ParseAndroidSha256Hex(nonHex, 64u, parsed), "reject non-hex sha256");
    }

    // Valid plugins[] parsing & SameAndroidHostManifest parity.
    {
        const char* validJson =
            "{\"runtime\":{\"workerThreads\":\"auto\"},"
            "\"ui\":{\"defaultTheme\":\"amber_rpg\"},"
            "\"plugins\":["
            "  {\"id\":\"alpha.v1\",\"path\":\"plugins/libalpha_v1.so\","
            "   \"symbol\":\"nova_plugin_custom_entry\","
            "   \"sha256\":\"BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD\","
            "   \"requiredCapabilities\":5},"
            "  {\"id\":\"beta_v2\",\"path\":\"plugins/libbeta_v2.so\"}"
            "]}";
        AndroidHostManifest m1{};
        AndroidHostManifest m2{};
        const auto r1 = ParseAndroidHostManifest(validJson, strlen(validJson), m1, 2, 8u);
        const auto r2 = ParseAndroidHostManifest(validJson, strlen(validJson), m2, 2, 8u);
        EXPECT(r1.IsOk() && r2.IsOk(), "valid full Android manifest parses cleanly");
        EXPECT(m1.plugins.present && m1.plugins.count == 2u, "2 plugins parsed");
        EXPECT(strcmp(m1.plugins.entries[0].id, "alpha.v1") == 0, "entry 0 id");
        EXPECT(strcmp(m1.plugins.entries[0].path, "plugins/libalpha_v1.so") == 0, "entry 0 path");
        EXPECT(strcmp(m1.plugins.entries[0].symbol, "nova_plugin_custom_entry") == 0, "entry 0 symbol");
        EXPECT(m1.plugins.entries[0].hasSha256 && m1.plugins.entries[0].requiredCapabilities == 5u, "entry 0 sha+caps");
        EXPECT(strcmp(m1.plugins.entries[1].id, "beta_v2") == 0 && !m1.plugins.entries[1].hasSha256, "entry 1 defaults");
        EXPECT(m1.plugins.entries[1].requiredCapabilities == kAndroidDefaultPluginCapabilities, "entry 1 default caps");
        EXPECT(SameAndroidHostManifest(m1, m2), "SameAndroidHostManifest identical");
        m2.plugins.entries[1].requiredCapabilities = 1u;
        EXPECT(!SameAndroidHostManifest(m1, m2), "SameAndroidHostManifest detects drift");
    }

    // Reject bad plugins[] manifests fail-closed.
    const char* badPlugins[] = {
        "{\"plugins\":\"not-array\"}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"../escape.so\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"/abs/liba.so\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"C:/liba.so\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.dll\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.SO\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/.so\"}]}",
        "{\"plugins\":[{\"id\":\"../bad\",\"path\":\"plugins/liba.so\"}]}",
        "{\"plugins\":[{\"id\":\"dup\",\"path\":\"plugins/liba.so\"},{\"id\":\"dup\",\"path\":\"plugins/libb.so\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"symbol\":\"123bad\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"symbol\":\"bad-sym\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"sha256\":\"short\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"requiredCapabilities\":-1}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\"}",
    };
    for (const char* bad : badPlugins) {
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(bad, strlen(bad), m, 2, 8u);
        EXPECT(!r.IsOk(), "bad plugins[] manifest rejected");
    }
}

void TestHostManifestDiagnosticsFormatting() {
    AndroidHostManifestDiagnostics diag{};
    diag.manifestParsed = true;
    diag.workerFromManifest = true;
    diag.requestedWorkerPolicy = kAndroidWorkerPolicyAuto;
    diag.activeWorkers = 4u;
    diag.hardwareConcurrency = 8u;
    diag.workerClamped = false;
    diag.uiThemeConfigured = true;
    diag.uiThemeMounted = true;
    memcpy(diag.defaultTheme, "nova-dark", 10u);
    diag.pluginManifestPresent = true;
    diag.declaredPluginCount = 2u;
    diag.loadedPluginCount = 2u;
    diag.unloadedPluginCount = 0u;
    diag.pluginLastStatus = 0;

    char line[512]{};
    const size_t n = FormatHostManifestDiagnosticLine(diag, line, sizeof(line));
    EXPECT(n > 40u && n < sizeof(line), "host manifest diagnostic line fits");
    EXPECT(Contains(line, "HostManifest parsed=1 workerPolicy=auto activeWorkers=4 hwConcurrency=8 "),
           "worker fields formatted");
    EXPECT(Contains(line, "workerSource=manifest workerClamped=0 uiTheme=nova-dark uiThemeConfigured=1 uiThemeMounted=1 "),
           "theme fields formatted");
    EXPECT(Contains(line, "pluginsDeclared=2 pluginsLoaded=2 pluginsUnloaded=0 pluginStatus=0"),
           "plugin fields formatted");
    printf("LOG_HOST_MANIFEST: %s\n", line);

    // Truncation boundaries (capacity = 0, 1, 24).
    char sentinel = 'Z';
    EXPECT(FormatHostManifestDiagnosticLine(diag, nullptr, 0u) == n, "null buffer reports exact len");
    EXPECT(FormatHostManifestDiagnosticLine(diag, &sentinel, 0u) == n && sentinel == 'Z', "cap 0 untouched");
    char one[1]{'Q'};
    EXPECT(FormatHostManifestDiagnosticLine(diag, one, 1u) == n && one[0] == '\0', "cap 1 null terminated");
    char tiny[24]{};
    EXPECT(FormatHostManifestDiagnosticLine(diag, tiny, sizeof(tiny)) == n && strlen(tiny) == 23u,
           "tiny buffer safely truncated");
}

void TestLiveDynamicPluginLoaderIntegration(const char* pluginRootDir) {
    if (pluginRootDir == nullptr || pluginRootDir[0] == '\0') {
        fprintf(stderr, "ERROR: plugin root directory argument required for live loader test\n");
        ++gFailures;
        return;
    }

    // Compute real SHA-256 digests of the compiled shared plugin binaries (`plugins/libalpha_v1.so`, `plugins/libbeta_v2.so`).
    char alphaPath[512]{};
    char betaPath[512]{};
    snprintf(alphaPath, sizeof(alphaPath), "%s/plugins/libalpha_v1.so", pluginRootDir);
    snprintf(betaPath, sizeof(betaPath), "%s/plugins/libbeta_v2.so", pluginRootDir);

    AndroidPluginSha256 alphaSha{};
    AndroidPluginSha256 betaSha{};
    char shaDiag[256]{};
    EXPECT(ComputeAndroidFileSha256(alphaPath, alphaSha, shaDiag, sizeof(shaDiag)), "compute alpha .so sha256");
    EXPECT(ComputeAndroidFileSha256(betaPath, betaSha, shaDiag, sizeof(shaDiag)), "compute beta .so sha256");

    char alphaHex[65]{};
    char betaHex[65]{};
    DigestToHexLower(alphaSha, alphaHex);
    DigestToHexLower(betaSha, betaHex);

    // 1. Load 2 plugins via manifest + SHA-256 preflight + custom symbol, then unload in strict reverse LIFO order.
    {
        char manifestJson[1024]{};
        snprintf(manifestJson, sizeof(manifestJson),
                 "{\"runtime\":{\"workerThreads\":4},\"ui\":{\"defaultTheme\":\"nova-dark\"},"
                 "\"plugins\":["
                 "{\"id\":\"alpha_v1\",\"path\":\"plugins/libalpha_v1.so\","
                 " \"symbol\":\"nova_plugin_custom_entry\",\"sha256\":\"%s\"},"
                 "{\"id\":\"beta_v2\",\"path\":\"plugins/libbeta_v2.so\",\"sha256\":\"%s\"}"
                 "]}",
                 alphaHex, betaHex);
        AndroidHostManifest manifest{};
        const auto parsed = ParseAndroidHostManifest(manifestJson, strlen(manifestJson), manifest, 2, 8u);
        EXPECT(parsed.IsOk(), "parse live 2-plugin manifest");

        AndroidPluginSession session{};
        char loadDiag[256]{};
        EXPECT(NovaDynamicPlugin_ActiveHandleCount() == 0u, "zero active handles before load");
        const int32_t st = LoadAndroidPluginSession(manifest.plugins, pluginRootDir, session,
                                                    loadDiag, sizeof(loadDiag));
        EXPECT(st == NOVA_EXT_OK, "LoadAndroidPluginSession succeeded for 2 plugins");
        EXPECT(session.loadedCount == 2u, "loadedCount == 2");
        EXPECT(NovaDynamicPlugin_ActiveHandleCount() == 2u, "2 live OS handles active");

        AndroidPluginUnloadReport report{};
        UnloadAndroidPluginSession(session, &report);
        EXPECT(report.unloadedCount == 2u && report.failedCount == 0u, "unloaded 2 cleanly");
        EXPECT(strcmp(report.unloadedIds[0], "beta_v2") == 0, "LIFO unload #1 is beta_v2");
        EXPECT(strcmp(report.unloadedIds[1], "alpha_v1") == 0, "LIFO unload #2 is alpha_v1");
        EXPECT(session.loadedCount == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u,
               "zero leaked handles after LIFO unload");

        // Idempotent second unload.
        AndroidPluginUnloadReport report2{};
        UnloadAndroidPluginSession(session, &report2);
        EXPECT(report2.unloadedCount == 0u && report2.failedCount == 0u, "second unload is idempotent");
    }

    // 2. SHA-256 digest mismatch must reject in preflight BEFORE OS load (zero handles opened).
    {
        char badHex[65]{};
        memcpy(badHex, alphaHex, 65u);
        badHex[0] = (badHex[0] == 'a') ? 'b' : 'a';

        char manifestJson[512]{};
        snprintf(manifestJson, sizeof(manifestJson),
                 "{\"plugins\":[{\"id\":\"alpha_tampered\",\"path\":\"plugins/libalpha_v1.so\",\"sha256\":\"%s\"}]}",
                 badHex);
        AndroidHostManifest manifest{};
        EXPECT(ParseAndroidHostManifest(manifestJson, strlen(manifestJson), manifest, 2, 8u).IsOk(),
               "parse tampered sha manifest");
        AndroidPluginSession session{};
        char loadDiag[256]{};
        const int32_t st = LoadAndroidPluginSession(manifest.plugins, pluginRootDir, session,
                                                    loadDiag, sizeof(loadDiag));
        EXPECT(st == NOVA_EXT_ERR_VALIDATION_FAILED, "sha256 mismatch rejected in preflight");
        EXPECT(Contains(loadDiag, "SHA-256"), "diagnostic mentions SHA-256");
        EXPECT(session.loadedCount == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u,
               "zero handles leaked after sha256 preflight reject");
    }

    // 3. Mid-batch failure rollback: plugin 1 loads cleanly, plugin 2 entry rejects init -> plugin 1 rolled back!
    {
        char manifestJson[1024]{};
        snprintf(manifestJson, sizeof(manifestJson),
                 "{\"plugins\":["
                 "{\"id\":\"alpha_ok\",\"path\":\"plugins/libalpha_v1.so\",\"sha256\":\"%s\"},"
                 "{\"id\":\"beta_fail\",\"path\":\"plugins/libbeta_v2.so\","
                 " \"symbol\":\"nova_plugin_failing_entry\",\"sha256\":\"%s\"}"
                 "]}",
                 alphaHex, betaHex);
        AndroidHostManifest manifest{};
        EXPECT(ParseAndroidHostManifest(manifestJson, strlen(manifestJson), manifest, 2, 8u).IsOk(),
               "parse mid-batch failure manifest");
        AndroidPluginSession session{};
        char loadDiag[256]{};
        const int32_t st = LoadAndroidPluginSession(manifest.plugins, pluginRootDir, session,
                                                    loadDiag, sizeof(loadDiag));
        EXPECT(st != NOVA_EXT_OK, "failing second plugin fails batch");
        EXPECT(session.loadedCount == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u,
               "rollback closed plugin 1 with zero leaked handles");
    }

    // 4. Empty plugins[] succeeds with zero handles; missing pluginRootDir & over-capacity count fail closed.
    {
        const char* emptyPluginsJson = "{\"plugins\":[]}";
        AndroidHostManifest emptyManifest{};
        EXPECT(ParseAndroidHostManifest(emptyPluginsJson, strlen(emptyPluginsJson), emptyManifest, 2, 8u).IsOk(),
               "parse empty plugins[] ok");
        EXPECT(emptyManifest.plugins.present && emptyManifest.plugins.count == 0u, "empty plugins[] flags");
        AndroidPluginSession session{};
        char loadDiag[256]{};
        EXPECT(LoadAndroidPluginSession(emptyManifest.plugins, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_OK,
               "empty plugins[] load ok");
        EXPECT(NovaDynamicPlugin_ActiveHandleCount() == 0u, "empty plugins[] zero handles");

        AndroidPluginManifest badCount{};
        badCount.present = true;
        badCount.count = kMaxAndroidManifestPlugins + 1u;
        EXPECT(LoadAndroidPluginSession(badCount, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_OUT_OF_CAPACITY,
               "over-capacity plugin manifest rejected");

        AndroidPluginManifest onePlugin{};
        onePlugin.present = true;
        onePlugin.count = 1u;
        memcpy(onePlugin.entries[0].id, "alpha_v1", 9u);
        memcpy(onePlugin.entries[0].path, "plugins/libalpha_v1.so", 23u);
        EXPECT(LoadAndroidPluginSession(onePlugin, nullptr, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_INVALID_ARGUMENT,
               "null pluginRootDir rejected");
        EXPECT(LoadAndroidPluginSession(onePlugin, "", session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_INVALID_ARGUMENT,
               "empty pluginRootDir rejected");
        EXPECT(NovaDynamicPlugin_ActiveHandleCount() == 0u, "invalid root dir zero leaked handles");
    }

    // 5. Direct-struct defense-in-depth (Round 6 hardening): unterminated fixed buffers, duplicate IDs,
    // missing .so file preflight, and safe reload over an already-active session.
    {
        AndroidPluginSession session{};
        char loadDiag[256]{};

        // Unterminated id / path / symbol buffers rejected by BoundedStrLen.
        AndroidPluginManifest unterminatedId{};
        unterminatedId.present = true;
        unterminatedId.count = 1u;
        memset(unterminatedId.entries[0].id, 'a', sizeof(unterminatedId.entries[0].id));
        memcpy(unterminatedId.entries[0].path, "plugins/libalpha_v1.so", 23u);
        EXPECT(LoadAndroidPluginSession(unterminatedId, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_VALIDATION_FAILED,
               "unterminated plugin id rejected");

        AndroidPluginManifest unterminatedPath{};
        unterminatedPath.present = true;
        unterminatedPath.count = 1u;
        memcpy(unterminatedPath.entries[0].id, "alpha_v1", 9u);
        memset(unterminatedPath.entries[0].path, 'p', sizeof(unterminatedPath.entries[0].path));
        EXPECT(LoadAndroidPluginSession(unterminatedPath, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_VALIDATION_FAILED,
               "unterminated plugin path rejected");

        AndroidPluginManifest unterminatedSym{};
        unterminatedSym.present = true;
        unterminatedSym.count = 1u;
        memcpy(unterminatedSym.entries[0].id, "alpha_v1", 9u);
        memcpy(unterminatedSym.entries[0].path, "plugins/libalpha_v1.so", 23u);
        memset(unterminatedSym.entries[0].symbol, 's', sizeof(unterminatedSym.entries[0].symbol));
        EXPECT(LoadAndroidPluginSession(unterminatedSym, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_VALIDATION_FAILED,
               "unterminated plugin symbol rejected");

        // Duplicate plugin id in direct struct rolls back plugin 0 cleanly.
        AndroidPluginManifest dupDirect{};
        dupDirect.present = true;
        dupDirect.count = 2u;
        memcpy(dupDirect.entries[0].id, "dup_id", 7u);
        memcpy(dupDirect.entries[0].path, "plugins/libalpha_v1.so", 23u);
        memcpy(dupDirect.entries[1].id, "dup_id", 7u);
        memcpy(dupDirect.entries[1].path, "plugins/libbeta_v2.so", 22u);
        EXPECT(LoadAndroidPluginSession(dupDirect, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_VALIDATION_FAILED,
               "direct struct duplicate id rejected");
        EXPECT(session.loadedCount == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u,
               "direct struct duplicate id rolled back plugin 0 cleanly");

        // Missing .so file rejected cleanly in SHA-256 preflight.
        AndroidPluginManifest missingSo{};
        missingSo.present = true;
        missingSo.count = 1u;
        memcpy(missingSo.entries[0].id, "ghost", 6u);
        memcpy(missingSo.entries[0].path, "plugins/libmissing_plugin.so", 29u);
        missingSo.entries[0].hasSha256 = true;
        missingSo.entries[0].expectedSha256 = alphaSha;
        EXPECT(LoadAndroidPluginSession(missingSo, pluginRootDir, session, loadDiag, sizeof(loadDiag)) ==
                   NOVA_EXT_ERR_VALIDATION_FAILED,
               "missing .so rejected in preflight");
        EXPECT(NovaDynamicPlugin_ActiveHandleCount() == 0u, "missing .so zero handles");

        // Reloading over an already-active session unloads previous handles before loading new set.
        AndroidPluginManifest firstSet{};
        firstSet.present = true;
        firstSet.count = 1u;
        memcpy(firstSet.entries[0].id, "alpha_first", 12u);
        memcpy(firstSet.entries[0].path, "plugins/libalpha_v1.so", 23u);
        firstSet.entries[0].hasSha256 = true;
        firstSet.entries[0].expectedSha256 = alphaSha;
        EXPECT(LoadAndroidPluginSession(firstSet, pluginRootDir, session, loadDiag, sizeof(loadDiag)) == NOVA_EXT_OK,
               "initial session load ok");
        EXPECT(session.loadedCount == 1u && NovaDynamicPlugin_ActiveHandleCount() == 1u, "initial 1 handle active");

        AndroidPluginManifest secondSet{};
        secondSet.present = true;
        secondSet.count = 1u;
        memcpy(secondSet.entries[0].id, "beta_second", 12u);
        memcpy(secondSet.entries[0].path, "plugins/libbeta_v2.so", 22u);
        secondSet.entries[0].hasSha256 = true;
        secondSet.entries[0].expectedSha256 = betaSha;
        EXPECT(LoadAndroidPluginSession(secondSet, pluginRootDir, session, loadDiag, sizeof(loadDiag)) == NOVA_EXT_OK,
               "reload over active session ok");
        EXPECT(session.loadedCount == 1u && NovaDynamicPlugin_ActiveHandleCount() == 1u,
               "reload replaced handle without leak");
        UnloadAndroidPluginSession(session, nullptr);
        EXPECT(session.loadedCount == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u,
               "final unload zero handles");
    }
}

void TestRound6ManifestHardeningContracts() {
    // 1. Atomic rollback on parse failure: pre-populated outManifest must not retain dirty state
    // when a later field (plugins[]) fails validation.
    {
        AndroidHostManifest m{};
        const char* good = "{\"runtime\":{\"workerThreads\":4},\"ui\":{\"defaultTheme\":\"nova-dark\"}}";
        EXPECT(ParseAndroidHostManifest(good, strlen(good), m, 2, 8u).IsOk(), "seed manifest ok");
        EXPECT(m.workers.hasWorkerThreads && m.uiTheme.hasDefaultTheme, "seed manifest populated");

        const char* partialFail =
            "{\"runtime\":{\"workerThreads\":3},\"ui\":{\"defaultTheme\":\"amber_rpg\"},"
            "\"plugins\":[{\"id\":\"bad\",\"path\":\"../escape.so\"}]}";
        const auto failRes = ParseAndroidHostManifest(partialFail, strlen(partialFail), m, 2, 8u);
        EXPECT(!failRes.IsOk() && failRes.status == ManifestParseStatus::UnsafePluginPath,
               "partial failure status is UnsafePluginPath");
        EXPECT(!m.workers.hasRuntimeBlock && !m.workers.hasWorkerThreads && !m.uiTheme.hasUiBlock &&
                   !m.uiTheme.hasDefaultTheme && !m.plugins.present && m.plugins.count == 0u,
               "failed parse leaves outManifest cleanly reset");
    }

    // 2. Oversized (> 1 MiB), empty, and null manifest JSON rejected fail-closed.
    {
        AndroidHostManifest m{};
        const char* tiny = "{}";
        EXPECT(ParseAndroidHostManifest(nullptr, 10u, m, 2, 8u).status == ManifestParseStatus::MalformedJson,
               "null manifest rejected");
        EXPECT(ParseAndroidHostManifest(tiny, 0u, m, 2, 8u).status == ManifestParseStatus::MalformedJson,
               "zero-len manifest rejected");
        EXPECT(ParseAndroidHostManifest(tiny, kMaxAndroidManifestJsonBytes + 1u, m, 2, 8u).status ==
                   ManifestParseStatus::MalformedJson,
               "oversized >1MiB manifest rejected");
        const char* uiSlice = nullptr;
        size_t uiLen = 0u;
        EXPECT(!ExtractAndroidManifestUiObjectSlice(nullptr, 10u, uiSlice, uiLen), "extract ui null rejected");
        EXPECT(!ExtractAndroidManifestUiObjectSlice(tiny, 0u, uiSlice, uiLen), "extract ui zero-len rejected");
        EXPECT(!ExtractAndroidManifestUiObjectSlice(tiny, kMaxAndroidManifestJsonBytes + 1u, uiSlice, uiLen),
               "extract ui oversized rejected");
    }

    // 3. Round 6 JSON unicode escape hardening: reject \u0000 and UTF-16 surrogates (D800..DFFF)
    // in both skipped strings and parsed strings, plus nesting depth > 32.
    const char* badJsonCases[] = {
        "{\"ignored\":\"\\u0000\"}",
        "{\"ignored\":\"\\uD800\"}",
        "{\"ignored\":\"\\uDFFF\"}",
        "{\"ignored\":\"\\uDC01\"}",
        "{\"ui\":{\"defaultTheme\":\"a\\u0000b\"}}",
        "{\"ui\":{\"defaultTheme\":\"a\\uD800b\"}}",
        "{\"ui\":{\"defaultTheme\":\"a\\uDFFFb\"}}",
        "{\"ui\":{\"defaultTheme\":\"a\\u123\"}}",
        "{\"ui\":{\"defaultTheme\":\"a\\u123G\"}}",
        "{\"runtime\":{\"workerThreads\":2},\"runtime\":{\"workerThreads\":3}}",
        "{\"ui\":{\"defaultTheme\":\"a\"},\"ui\":{\"defaultTheme\":\"b\"}}",
        "{\"plugins\":[{\"id\":\"a\",\"id\":\"b\",\"path\":\"plugins/liba.so\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"path\":\"plugins/libb.so\"}]}",
        "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.so\",\"symbol\":\"s1\",\"symbol\":\"s2\"}]}",
        "{\"uiThemesJson\":\"ui/a.json\",\"ui\":{\"themesJson\":\"ui/b.json\"}}",
        "{\"runtime2d\":{\"uiThemesJson\":\"../evil.json\"}}",
    };
    for (const char* bad : badJsonCases) {
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(bad, strlen(bad), m, 2, 8u);
        EXPECT(!r.IsOk(), "round6 hardened json case rejected");
    }

    // Deep nesting > kMaxManifestJsonDepth (32) rejected.
    {
        char deep[256]{};
        size_t pos = 0u;
        memcpy(deep + pos, "{\"x\":", 5u);
        pos += 5u;
        for (int i = 0; i < 40; ++i) deep[pos++] = '[';
        for (int i = 0; i < 40; ++i) deep[pos++] = ']';
        deep[pos++] = '}';
        deep[pos] = '\0';
        AndroidHostManifest m{};
        EXPECT(ParseAndroidHostManifest(deep, pos, m, 2, 8u).status == ManifestParseStatus::MalformedJson,
               "excessive json nesting depth rejected");
    }

    // Valid BMP \u0061 escape decodes to 'a'.
    {
        const char* bmpJson = "{\"runtime\":{\"workerThreads\":\"\\u0061uto\"},\"ui\":{\"defaultTheme\":\"\\u0061lpha\"}}";
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(bmpJson, strlen(bmpJson), m, 2, 8u);
        EXPECT(r.IsOk() && m.workers.requestedPolicy == kAndroidWorkerPolicyAuto &&
                   strcmp(m.uiTheme.defaultTheme, "alpha") == 0,
               "valid BMP unicode escape decoded");
    }

    // Matching uiThemesJson across top-level, ui, and runtime2d is accepted.
    {
        const char* matchPaths =
            "{\"uiThemesJson\":\"ui/themes.json\",\"ui\":{\"themesJson\":\"ui/themes.json\"},"
            "\"runtime2d\":{\"uiThemesJson\":\"ui/themes.json\"}}";
        AndroidHostManifest m{};
        const auto r = ParseAndroidHostManifest(matchPaths, strlen(matchPaths), m, 2, 8u);
        EXPECT(r.IsOk() && m.uiTheme.hasThemesJson && strcmp(m.uiTheme.themesJsonPath, "ui/themes.json") == 0,
               "matching uiThemesJson paths accepted");
    }

    // 4. Round 6 hardened relative path validators (DEL, control chars, hidden dot segments,
    // trailing dot/space, shell/glob/URI metacharacters, embedded `..`).
    const char* badSafePaths[] = {
        "",
        ".hidden.json",
        "ui/.hidden.json",
        "ui/themes.",
        "ui/themes ",
        "ui/a..b.json",
        "ui/themes\x7f.json",
        "ui/themes\x01.json",
        "ui//themes.json",
    };
    for (const char* p : badSafePaths) {
        EXPECT(!ValidateAndroidSafeRelativePath(p, strlen(p)), "hardened safe relative path rejected");
    }
    const char* badSoMeta[] = {
        "plugins/liba..b.so",
        "plugins/.liba.so",
        "plugins./liba.so",
        "plugins/liba*.so",
        "plugins/liba?.so",
        "plugins/liba\"b.so",
        "plugins/liba<b.so",
        "plugins/liba>b.so",
        "plugins/liba|b.so",
        "plugins/liba%20.so",
        "plugins/liba b.so",
        "plugins/liba\x7f.so",
    };
    for (const char* p : badSoMeta) {
        EXPECT(!ValidateAndroidPluginRelativeSoPath(p, strlen(p)), "hardened .so path metachar rejected");
    }

    // 5. Boundary plugin counts: exactly 16 succeeds; 17 fails with TooManyPlugins at index 16.
    {
        char buf[4096]{};
        auto buildPluginsJson = [&](uint32_t count) -> size_t {
            size_t pos = static_cast<size_t>(snprintf(buf, sizeof(buf), "{\"plugins\":["));
            for (uint32_t i = 0u; i < count; ++i) {
                pos += static_cast<size_t>(
                    snprintf(buf + pos, sizeof(buf) - pos, "%s{\"id\":\"p%u\",\"path\":\"plugins/libp%u.so\"}",
                             i > 0u ? "," : "", static_cast<unsigned>(i), static_cast<unsigned>(i)));
            }
            pos += static_cast<size_t>(snprintf(buf + pos, sizeof(buf) - pos, "]}"));
            return pos;
        };
        AndroidHostManifest m16{};
        const size_t len16 = buildPluginsJson(kMaxAndroidManifestPlugins);
        const auto r16 = ParseAndroidHostManifest(buf, len16, m16, 2, 8u);
        EXPECT(r16.IsOk() && m16.plugins.count == kMaxAndroidManifestPlugins, "16 plugins exact boundary ok");

        AndroidHostManifest m17{};
        const size_t len17 = buildPluginsJson(kMaxAndroidManifestPlugins + 1u);
        const auto r17 = ParseAndroidHostManifest(buf, len17, m17, 2, 8u);
        EXPECT(!r17.IsOk() && r17.status == ManifestParseStatus::TooManyPlugins &&
                   r17.errorIndex == kMaxAndroidManifestPlugins,
               "17 plugins rejected with TooManyPlugins");
    }

    // 6. Invalid default worker policy & ResolveAndroidWorkerPolicy bounds (hw=0, invalid policies).
    {
        AndroidHostManifest m{};
        const char* okJs = "{}";
        EXPECT(ParseAndroidHostManifest(okJs, strlen(okJs), m, -2, 8u).status ==
                   ManifestParseStatus::InvalidWorkerThreads,
               "invalid negative default worker policy rejected");
        EXPECT(ParseAndroidHostManifest(okJs, strlen(okJs), m, 9, 8u).status ==
                   ManifestParseStatus::InvalidWorkerThreads,
               "invalid oversized default worker policy rejected");

        AndroidWorkerThreadManifest w{};
        EXPECT(ResolveAndroidWorkerPolicy(kAndroidWorkerPolicyAuto, 0u, w) && w.effectiveWorkers == 0u &&
                   w.clampedForPlatform,
               "hw=0 auto resolves to 0 clamped");
        EXPECT(!ResolveAndroidWorkerPolicy(-2, 4u, w) && !w.valid, "policy -2 invalid");
        EXPECT(!ResolveAndroidWorkerPolicy(9, 4u, w) && !w.valid, "policy 9 invalid");
    }

    // 7. Round 6 FormatHostManifestDiagnosticLine sanitization: out-of-range workerPolicy clamping,
    // unterminated defaultTheme, invalid defaultTheme, and empty defaultTheme.
    {
        AndroidHostManifestDiagnostics d{};
        d.requestedWorkerPolicy = -5;
        memset(d.defaultTheme, 'a', sizeof(d.defaultTheme)); // Intentionally unterminated!
        char line[512]{};
        const size_t n = FormatHostManifestDiagnosticLine(d, line, sizeof(line));
        EXPECT(n > 0u && n < sizeof(line), "sanitized diagnostic line fits");
        EXPECT(Contains(line, "workerPolicy=0 "), "negative workerPolicy clamped to 0 in log");
        EXPECT(Contains(line, "uiTheme=invalid "), "unterminated defaultTheme sanitized to invalid");

        d = AndroidHostManifestDiagnostics{};
        d.requestedWorkerPolicy = 99;
        memcpy(d.defaultTheme, "../evil", 8u);
        (void)FormatHostManifestDiagnosticLine(d, line, sizeof(line));
        EXPECT(Contains(line, "workerPolicy=8 "), "oversized workerPolicy clamped to 8 in log");
        EXPECT(Contains(line, "uiTheme=invalid "), "unsafe defaultTheme sanitized to invalid");

        d = AndroidHostManifestDiagnostics{};
        d.requestedWorkerPolicy = 0;
        (void)FormatHostManifestDiagnosticLine(d, line, sizeof(line));
        EXPECT(Contains(line, "uiTheme=none "), "empty defaultTheme formatted as none");
    }

    // 8. ComputeAndroidFileSha256 negative paths & ManifestParseStatusName non-empty coverage.
    {
        AndroidPluginSha256 out{};
        char diag[128]{};
        EXPECT(!ComputeAndroidFileSha256(nullptr, out, diag, sizeof(diag)), "null file sha256 rejected");
        EXPECT(!ComputeAndroidFileSha256("", out, diag, sizeof(diag)), "empty file sha256 rejected");
        EXPECT(!ComputeAndroidFileSha256("__nova_nonexistent_plugin_file__.so", out, diag, sizeof(diag)),
               "missing file sha256 rejected");
        EXPECT(strlen(ManifestParseStatusName(ManifestParseStatus::Ok)) > 0u &&
                   strlen(ManifestParseStatusName(ManifestParseStatus::UnsafePluginPath)) > 0u &&
                   strlen(ManifestParseStatusName(ManifestParseStatus::TooManyPlugins)) > 0u &&
                   strlen(ManifestParseStatusName(static_cast<ManifestParseStatus>(255))) > 0u,
               "ManifestParseStatusName covers valid and fallback values");
    }
}

} // namespace

int main(int argc, char** argv) {
    TestWorkerThreadsParsingAndResolution();
    TestUiDefaultThemeValidationAndParsing();
    TestPluginManifestSoPathAndDigestValidation();
    TestHostManifestDiagnosticsFormatting();
    TestRound6ManifestHardeningContracts();
    const char* pluginRoot = (argc > 1) ? argv[1] : "";
    TestLiveDynamicPluginLoaderIntegration(pluginRoot);
    printf("ANDROID_HOST_MANIFEST %s checks=%d failures=%d active_handles=%u\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures,
           static_cast<unsigned>(NovaDynamicPlugin_ActiveHandleCount()));
    return gFailures == 0 ? 0 : 1;
}
