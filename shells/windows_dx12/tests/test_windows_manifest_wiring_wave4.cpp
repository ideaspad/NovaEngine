// Wave 4 comprehensive MSVC tests for Windows DX12 host manifest wiring (strictly zero-STL):
//   1. ui.defaultTheme & uiThemesJson parsing, cross-check, and Wave 2 auto-mount (built-in & custom themes)
//   2. Malformed theme config / digest mismatch fail-closed without corrupting startup
//   3. Native `.dll` plugin manifest parsing & strict relative path-traversal rejection
//   4. SHA-256 preflight digest mismatch rejection BEFORE LoadLibraryW
//   5. Valid multi-DLL load/negotiate (default + custom entry symbol), partial-failure rollback,
//      InitializeWindowsPackage ready-failure rollback, and strict reverse-order shutdown unload (zero leaked handles).

#include "../windows_manifest_wiring.hpp"
#include "../windows_plugin_wiring.hpp"
#include "../windows_startup.hpp"

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "script_world_api.hpp"
#include "ui_window_stack.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace nova::runtime2d {
[[nodiscard]] ui::UiThemeState QueryRuntimeUiThemeState(const Runtime2DApp& app) noexcept;
} // namespace nova::runtime2d

namespace {

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;
using namespace nova::windows;

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);          \
            return false;                                                             \
        }                                                                             \
    } while (false)

constexpr char kTestHudRml[] =
    "<rml><head><title>Wave4</title><link type=\"text/rcss\" href=\"hud.rcss\"/></head>"
    "<body><div id=\"hud_bar\"><span id=\"hud_title\">Wave4</span>"
    "<span id=\"hud_level\">L1</span><span id=\"hud_score\">0</span>"
    "<span id=\"hud_status\">OK</span>"
    "<button id=\"btn_action\">Act</button>"
    "<button id=\"btn_locale\">EN</button>"
    "<button id=\"btn_restart\">Reset</button></div></body></rml>";

constexpr char kTestHudRcss[] =
    "body { width: 640px; height: 384px; margin: 0px; background-color: #10141dff; color: #f0f4f8ff; }"
    "#hud_bar { display: block; width: 620px; height: 48px; padding: 8px; }"
    "button { display: inline-block; width: 64px; height: 28px; margin-right: 6px; }";

struct DummyScript final : IScriptHost2D {
    Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
    Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
        count = 0u;
        return {};
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
    Result<void> Reset() noexcept override { return {}; }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x573454455354); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return {}; }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return {}; }
};

void FormatDigestHex64(const LayoutDigest32& d, char out[65]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < 32u; ++i) {
        out[i * 2u] = kHex[(d.bytes[i] >> 4u) & 0xFu];
        out[i * 2u + 1u] = kHex[d.bytes[i] & 0xFu];
    }
    out[64] = '\0';
}

bool EnsureDirUtf8(const char* path) noexcept {
    if (CreateDirectoryA(path, nullptr)) {
        return true;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

bool WriteTextFile(const char* path, const char* content) noexcept {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || f == nullptr) {
        return false;
    }
    const size_t len = strlen(content);
    const size_t written = len > 0u ? fwrite(content, 1u, len, f) : 0u;
    fclose(f);
    return written == len;
}

bool ComputeFileDigestHex(const char* path, AllocatorContext alloc, char outHex[65], uint64_t& outSize) noexcept {
    outHex[0] = '\0';
    outSize = 0u;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    outSize = static_cast<uint64_t>(sz);
    Array<uint8_t> buf(alloc);
    if (sz > 0 && !buf.Reserve(static_cast<size_t>(sz))) {
        fclose(f);
        return false;
    }
    uint8_t chunk[4096]{};
    size_t rem = static_cast<size_t>(sz);
    while (rem > 0u) {
        const size_t want = rem < sizeof(chunk) ? rem : sizeof(chunk);
        const size_t got = fread(chunk, 1u, want, f);
        if (got != want) {
            fclose(f);
            return false;
        }
        for (size_t i = 0u; i < got; ++i) {
            if (!buf.TryPushBack(chunk[i])) {
                fclose(f);
                return false;
            }
        }
        rem -= got;
    }
    fclose(f);
    const LayoutDigest32 d = ComputeSha256(buf.AsSpan());
    FormatDigestHex64(d, outHex);
    return true;
}

bool IsDllLoadedInProcess(const char* utf8Path) noexcept {
    const int len = static_cast<int>(strlen(utf8Path));
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path, len, nullptr, 0);
    if (wlen <= 0 || wlen >= 512) {
        return false;
    }
    wchar_t wpath[512]{};
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path, len, wpath, wlen);
    wpath[wlen] = L'\0';
    return GetModuleHandleW(wpath) != nullptr;
}

void DeleteFileQuiet(const char* path) noexcept {
    (void)DeleteFileA(path);
}

void RemoveDirQuiet(const char* path) noexcept {
    (void)RemoveDirectoryA(path);
}

bool WritePackageFiles(const char* pkgDir, const char* bootExtraJson, const char* manifestExtraJson,
                       const char* extraArtifactJson, AllocatorContext alloc) noexcept {
    char contentDir[512]{};
    snprintf(contentDir, sizeof(contentDir), "%s/content", pkgDir);
    if (!EnsureDirUtf8(pkgDir) || !EnsureDirUtf8(contentDir)) {
        return false;
    }

    char bootBuf[8192]{};
    snprintf(bootBuf, sizeof(bootBuf),
             "{\"buildId\":\"w4-build-1\",\"gameId\":\"w4_game\"%s%s}",
             (bootExtraJson != nullptr && bootExtraJson[0] != '\0') ? "," : "",
             bootExtraJson != nullptr ? bootExtraJson : "");

    char bootPath[512]{};
    snprintf(bootPath, sizeof(bootPath), "%s/content/bootstrap.pak", pkgDir);
    if (!WriteTextFile(bootPath, bootBuf)) {
        return false;
    }

    char bootHex[65]{};
    uint64_t bootSize = 0u;
    if (!ComputeFileDigestHex(bootPath, alloc, bootHex, bootSize)) {
        return false;
    }

    char manifestBuf[16384]{};
    snprintf(manifestBuf, sizeof(manifestBuf),
             "{"
             "\"schemaVersion\":1,"
             "\"engineABI\":1,"
             "\"target\":\"windows\","
             "\"buildId\":\"w4-build-1\","
             "\"gameId\":\"w4_game\","
             "\"capabilityTable\":{\"gpuBackend\":\"D3D12\"},"
             "\"artifacts\":["
             "  {\"path\":\"content/bootstrap.pak\",\"bundleId\":\"bootstrap\",\"sizeBytes\":%llu,\"sha256\":\"%s\"}%s%s"
             "]%s%s"
             "}",
             static_cast<unsigned long long>(bootSize), bootHex,
             (extraArtifactJson != nullptr && extraArtifactJson[0] != '\0') ? "," : "",
             extraArtifactJson != nullptr ? extraArtifactJson : "",
             (manifestExtraJson != nullptr && manifestExtraJson[0] != '\0') ? "," : "",
             manifestExtraJson != nullptr ? manifestExtraJson : "");

    char manifestPath[512]{};
    snprintf(manifestPath, sizeof(manifestPath), "%s/build-manifest.json", pkgDir);
    return WriteTextFile(manifestPath, manifestBuf);
}

// ============================================================================
// 1. Standalone UI Theme Manifest Parsing Tests
// ============================================================================
bool TestUiThemeManifestParsing() noexcept {
    // Absent ui block is valid and returns empty config.
    {
        auto r = ParseWindowsManifestUiThemeConfig(StringView("{\"schemaVersion\":1}"));
        CHECK(r.IsOk());
        CHECK(!r.Value().hasUiBlock && !r.Value().hasDefaultTheme && !r.Value().hasThemesJson);
    }
    // Null ui block is valid.
    {
        auto r = ParseWindowsManifestUiThemeConfig(StringView("{\"ui\":null}"));
        CHECK(r.IsOk());
        CHECK(!r.Value().hasUiBlock);
    }
    // Valid ui.defaultTheme + runtime2d.uiThemesJson.
    {
        auto r = ParseWindowsManifestUiThemeConfig(
            StringView("{\"ui\":{\"defaultTheme\":\"nova-dark\"},\"runtime2d\":{\"uiThemesJson\":\"ui/themes.json\"}}"));
        CHECK(r.IsOk());
        CHECK(r.Value().hasUiBlock && r.Value().hasDefaultTheme && r.Value().hasThemesJson);
        CHECK(strcmp(r.Value().defaultTheme, "nova-dark") == 0);
        CHECK(strcmp(r.Value().themesJsonPath, "ui/themes.json") == 0);
    }
    // Reject malformed / unsafe theme IDs & paths.
    const char* badCases[] = {
        "{bad json",
        "{\"ui\":123}",
        "{\"ui\":{\"defaultTheme\":\"\"}}",
        "{\"ui\":{\"defaultTheme\":\"../evil\"}}",
        "{\"ui\":{\"defaultTheme\":\"a..b\"}}",
        "{\"ui\":{\"defaultTheme\":\"-bad\"}}",
        "{\"ui\":{\"defaultTheme\":42}}",
        "{\"ui\":{\"themesJson\":\"../escape.json\"}}",
        "{\"ui\":{\"themesJson\":\"/abs/themes.json\"}}",
        "{\"ui\":{\"themesJson\":\"C:/themes.json\"}}",
        "{\"ui\":{\"themesJson\":\"ui\\\\themes.json\"}}",
        "{\"ui\":{\"themes\":\"not_array\"}}",
        "{\"runtime2d\":{\"uiThemesJson\":\"../themes.json\"}}",
        "{\"ui\":{\"themesJson\":\"ui/a.json\"},\"runtime2d\":{\"uiThemesJson\":\"ui/b.json\"}}",
    };
    for (const char* bad : badCases) {
        auto r = ParseWindowsManifestUiThemeConfig(StringView(bad));
        CHECK(r.IsErr());
    }
    printf("PASS TestUiThemeManifestParsing\n");
    return true;
}

// ============================================================================
// 2. Standalone Plugin Manifest Parsing & Path-Traversal Rejection Tests
// ============================================================================
bool TestPluginManifestParsingAndPathTraversal() noexcept {
    // Absent and null plugins[] are valid no-ops.
    {
        auto r1 = ParseWindowsPluginManifest(StringView("{\"schemaVersion\":1}"));
        CHECK(r1.IsOk() && !r1.Value().present && r1.Value().count == 0u);
        auto r2 = ParseWindowsPluginManifest(StringView("{\"plugins\":null}"));
        CHECK(r2.IsOk() && !r2.Value().present && r2.Value().count == 0u);
        auto r3 = ParseWindowsPluginManifest(StringView("{\"plugins\":[]}"));
        CHECK(r3.IsOk() && r3.Value().present && r3.Value().count == 0u);
    }
    // Valid multi-entry manifest with optional symbol and optional sha256.
    {
        const char* validJson =
            "{"
            "\"plugins\":["
            "  {\"id\":\"core-ext\",\"path\":\"plugins/core.dll\"},"
            "  {\"id\":\"custom_ext.v2\",\"path\":\"plugins/sub/custom.DLL\","
            "   \"symbol\":\"nova_win32_custom_entry\","
            "   \"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}"
            "]"
            "}";
        auto r = ParseWindowsPluginManifest(StringView(validJson));
        CHECK(r.IsOk());
        CHECK(r.Value().present && r.Value().count == 2u);
        CHECK(strcmp(r.Value().entries[0].id, "core-ext") == 0);
        CHECK(strcmp(r.Value().entries[0].path, "plugins/core.dll") == 0);
        CHECK(r.Value().entries[0].symbol[0] == '\0');
        CHECK(!r.Value().entries[0].hasSha256);
        CHECK(strcmp(r.Value().entries[1].id, "custom_ext.v2") == 0);
        CHECK(strcmp(r.Value().entries[1].path, "plugins/sub/custom.DLL") == 0);
        CHECK(strcmp(r.Value().entries[1].symbol, "nova_win32_custom_entry") == 0);
        CHECK(r.Value().entries[1].hasSha256 && !r.Value().entries[1].expectedSha256.IsZero());
    }
    // Exhaustive path-traversal and unsafe path rejection.
    const char* badPaths[] = {
        "",
        ".dll",
        "plugins/.dll",
        "../evil.dll",
        "plugins/../../evil.dll",
        "plugins/../evil.dll",
        "./plugin.dll",
        "plugins/./plugin.dll",
        "/abs/plugin.dll",
        "\\abs\\plugin.dll",
        "C:/Windows/System32/kernel32.dll",
        "C:\\evil.dll",
        "plugins\\win.dll",
        "\\\\server\\share\\evil.dll",
        "plugins/a.dll:stream",
        "plugins//a.dll",
        "plugins/not_a_dll.exe",
        "plugins/no_extension",
    };
    for (const char* p : badPaths) {
        CHECK(!ValidateWindowsPluginRelativePath(StringView(p)));
    }
    // Manifest JSON rejection cases.
    const char* badManifests[] = {
        "{corrupt",
        "{\"plugins\":{}}",
        "{\"plugins\":[123]}",
        "{\"plugins\":[{\"path\":\"plugins/a.dll\"}]}",
        "{\"plugins\":[{\"id\":\"../bad\",\"path\":\"plugins/a.dll\"}]}",
        "{\"plugins\":[{\"id\":\"dup\",\"path\":\"plugins/a.dll\"},{\"id\":\"dup\",\"path\":\"plugins/b.dll\"}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"../evil.dll\"}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"C:/evil.dll\"}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"plugins/a.dll\",\"symbol\":\"123bad\"}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"plugins/a.dll\",\"symbol\":99}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"plugins/a.dll\",\"sha256\":\"short\"}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"plugins/a.dll\","
        "  \"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}",
        "{\"plugins\":[{\"id\":\"p1\",\"path\":\"plugins/a.dll\","
        "  \"sha256\":\"zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz\"}]}",
    };
    for (const char* bad : badManifests) {
        auto r = ParseWindowsPluginManifest(StringView(bad));
        CHECK(r.IsErr());
    }
    printf("PASS TestPluginManifestParsingAndPathTraversal\n");
    return true;
}

// ============================================================================
// 3. End-to-End UI Theme Auto-Mount (Built-in, uiThemesJson, Fail-Closed)
// ============================================================================
bool TestUiThemeAutoMountEndToEnd(HeapAllocator& heap, const char* rootTmpDir) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    auto initUiApp = [&](Runtime2DApp& app, DummyScript& script) noexcept -> bool {
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &script;
        cfg.gameId = StringView("w4_game");
        cfg.buildId = StringView("w4-build-1");
        cfg.sessionId = 41001u;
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
        cfg.rmlOverrideUtf8 = StringView(kTestHudRml);
        cfg.rcssOverrideUtf8 = StringView(kTestHudRcss);
        return app.Initialize(cfg).IsOk();
    };

    // 3a. Built-in ui.defaultTheme = "nova-dark".
    {
        char pkgDir[512]{};
        snprintf(pkgDir, sizeof(pkgDir), "%s/pkg_theme_builtin", rootTmpDir);
        const char* uiSnippet = "\"ui\":{\"defaultTheme\":\"nova-dark\"}";
        CHECK(WritePackageFiles(pkgDir, uiSnippet, uiSnippet, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initUiApp(app, script));
        WindowsColdStartState state{};
        const Result<void> wired =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(wired.IsOk());
        CHECK(state.manifestLoaded && state.uiThemeConfigured && state.uiThemeMounted);
        CHECK(strcmp(state.activeUiTheme, "nova-dark") == 0);
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("nova-dark")));
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 3b. External uiThemesJson ("ui/themes.json" -> content/ui/themes.json) with custom theme "amber_rpg".
    {
        char pkgDir[512]{};
        char uiDir[512]{};
        char themesPath[512]{};
        snprintf(pkgDir, sizeof(pkgDir), "%s/pkg_theme_external", rootTmpDir);
        snprintf(uiDir, sizeof(uiDir), "%s/content", pkgDir);
        CHECK(EnsureDirUtf8(pkgDir) && EnsureDirUtf8(uiDir));
        snprintf(uiDir, sizeof(uiDir), "%s/content/ui", pkgDir);
        CHECK(EnsureDirUtf8(uiDir));
        snprintf(themesPath, sizeof(themesPath), "%s/content/ui/themes.json", pkgDir);

        const char* themesJsonContent =
            "{"
            "\"schemaVersion\":1,"
            "\"defaultTheme\":\"nova-dark\","
            "\"themes\":["
            "  {"
            "    \"id\":\"amber_rpg\","
            "    \"verifyCriticalHitTargets\":true,"
            "    \"tokens\":["
            "      {\"name\":\"color.panel.bg\",\"kind\":\"color\",\"value\":\"#2a1f14ff\"},"
            "      {\"name\":\"color.text.primary\",\"kind\":\"color\",\"value\":\"#fff4d6ff\"},"
            "      {\"name\":\"spacing.panel\",\"kind\":\"spacing\",\"value\":16.0},"
            "      {\"name\":\"spacing.gap\",\"kind\":\"spacing\",\"value\":10.0},"
            "      {\"name\":\"font.scale.title\",\"kind\":\"fontScale\",\"value\":1.25}"
            "    ]"
            "  }"
            "]"
            "}";
        CHECK(WriteTextFile(themesPath, themesJsonContent));
        char themesHex[65]{};
        uint64_t themesSize = 0u;
        CHECK(ComputeFileDigestHex(themesPath, heap.Context(), themesHex, themesSize));

        char extraArt[512]{};
        snprintf(extraArt, sizeof(extraArt),
                 "{\"path\":\"content/ui/themes.json\",\"bundleId\":\"content\",\"sizeBytes\":%llu,\"sha256\":\"%s\"}",
                 static_cast<unsigned long long>(themesSize), themesHex);

        const char* bootExtra = "\"ui\":{\"defaultTheme\":\"amber_rpg\"},\"runtime2d\":{\"uiThemesJson\":\"ui/themes.json\"}";
        const char* manExtra = "\"ui\":{\"defaultTheme\":\"amber_rpg\"}";
        CHECK(WritePackageFiles(pkgDir, bootExtra, manExtra, extraArt, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initUiApp(app, script));
        WindowsColdStartState state{};
        const Result<void> wired =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(wired.IsOk());
        CHECK(state.manifestLoaded && state.uiThemeConfigured && state.uiThemeMounted);
        CHECK(strcmp(state.activeUiTheme, "amber_rpg") == 0);
        CHECK(strcmp(state.uiThemesJsonPath, "ui/themes.json") == 0);
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("amber_rpg")));
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 3c. Fail-closed on unknown defaultTheme without corrupting live UI session.
    {
        char pkgDir[512]{};
        snprintf(pkgDir, sizeof(pkgDir), "%s/pkg_theme_unknown", rootTmpDir);
        const char* badUi = "\"ui\":{\"defaultTheme\":\"nonexistent_theme\"}";
        CHECK(WritePackageFiles(pkgDir, badUi, badUi, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initUiApp(app, script));
        WindowsColdStartState state{};
        const Result<void> wired =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(wired.IsErr());
        CHECK(!state.uiThemeMounted && state.activeUiTheme[0] == '\0');
        CHECK(QueryRuntimeUiThemeState(app).activeThemeId.Equals(StringView("default")));
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 3d. Fail-closed on manifest vs bootstrap ui.defaultTheme disagreement.
    {
        char pkgDir[512]{};
        snprintf(pkgDir, sizeof(pkgDir), "%s/pkg_theme_mismatch", rootTmpDir);
        CHECK(WritePackageFiles(pkgDir, "\"ui\":{\"defaultTheme\":\"nova-dark\"}",
                                "\"ui\":{\"defaultTheme\":\"default\"}", nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initUiApp(app, script));
        WindowsColdStartState state{};
        const Result<void> wired =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(wired.IsErr());
        CHECK(!state.uiThemeMounted);
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 3e. Fail-closed on tampered ui/themes.json SHA-256 digest.
    {
        char pkgDir[512]{};
        char uiDir[512]{};
        char themesPath[512]{};
        snprintf(pkgDir, sizeof(pkgDir), "%s/pkg_theme_badsha", rootTmpDir);
        snprintf(uiDir, sizeof(uiDir), "%s/content", pkgDir);
        CHECK(EnsureDirUtf8(pkgDir) && EnsureDirUtf8(uiDir));
        snprintf(uiDir, sizeof(uiDir), "%s/content/ui", pkgDir);
        CHECK(EnsureDirUtf8(uiDir));
        snprintf(themesPath, sizeof(themesPath), "%s/content/ui/themes.json", pkgDir);
        CHECK(WriteTextFile(themesPath, "{\"defaultTheme\":\"nova-dark\",\"themes\":[]}"));
        const char* wrongArt =
            "{\"path\":\"content/ui/themes.json\",\"bundleId\":\"content\",\"sizeBytes\":38,"
            "\"sha256\":\"1111111111111111111111111111111111111111111111111111111111111111\"}";
        CHECK(WritePackageFiles(pkgDir, "\"runtime2d\":{\"uiThemesJson\":\"ui/themes.json\"}", nullptr, wrongArt,
                                heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initUiApp(app, script));
        WindowsColdStartState state{};
        const Result<void> wired =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(wired.IsErr());
        CHECK(!state.uiThemeMounted);
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    printf("PASS TestUiThemeAutoMountEndToEnd\n");
    return true;
}

// ============================================================================
// 4. Native DLL Plugin Digest Mismatch, Traversal, Multi-Load, Rollback,
//    and Clean Reverse-Order Shutdown Unload (Zero Leaked DLL Handles)
// ============================================================================
bool TestNativeDllPluginLifecycle(HeapAllocator& heap, const char* rootTmpDir) noexcept {
    CHECK(NovaDynamicPlugin_IsSupported() == 1u);
    CHECK(NovaDynamicPlugin_ActiveHandleCount() == 0u);

    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto devRes = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(devRes.IsOk());
    auto& dev = *devRes.Value();

    auto initApp = [&](Runtime2DApp& app, DummyScript& script) noexcept -> bool {
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &script;
        cfg.gameId = StringView("w4_game");
        cfg.buildId = StringView("w4-build-1");
        cfg.sessionId = 42001u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        return app.Initialize(cfg).IsOk();
    };

    char pkgDir[512]{};
    char pluginsDir[512]{};
    char dllA[512]{};
    char dllB[512]{};
    snprintf(pkgDir, sizeof(pkgDir), "%s/pkg_plugins", rootTmpDir);
    snprintf(pluginsDir, sizeof(pluginsDir), "%s/plugins", pkgDir);
    snprintf(dllA, sizeof(dllA), "%s/plugins/plugin_a.dll", pkgDir);
    snprintf(dllB, sizeof(dllB), "%s/plugins/plugin_b.dll", pkgDir);
    CHECK(EnsureDirUtf8(pkgDir) && EnsureDirUtf8(pluginsDir));
    CHECK(CopyFileA(NOVA_WIN32_TEST_PLUGIN_PATH, dllA, FALSE) != FALSE);
    CHECK(CopyFileA(NOVA_WIN32_TEST_PLUGIN_PATH, dllB, FALSE) != FALSE);

    char shaA[65]{}, shaB[65]{};
    uint64_t sizeA = 0u, sizeB = 0u;
    CHECK(ComputeFileDigestHex(dllA, heap.Context(), shaA, sizeA));
    CHECK(ComputeFileDigestHex(dllB, heap.Context(), shaB, sizeB));
    CHECK(sizeA > 0u && sizeB > 0u);

    // 4a. Digest mismatch rejected in SHA-256 preflight BEFORE LoadLibraryW!
    {
        const char* badShaManifest =
            "\"plugins\":[{"
            "  \"id\":\"plugin-a\","
            "  \"path\":\"plugins/plugin_a.dll\","
            "  \"sha256\":\"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\""
            "}]";
        CHECK(WritePackageFiles(pkgDir, nullptr, badShaManifest, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initApp(app, script));
        WindowsColdStartState state{};
        const Result<void> res =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(res.IsErr());
        CHECK(res.Code() == ErrorCode::IncompatibleContent);
        CHECK(state.loadedPluginCount == 0u);
        CHECK(state.pluginLastStatus == NOVA_EXT_ERR_VALIDATION_FAILED);
        CHECK(strstr(state.pluginDiagnostic, "SHA-256") != nullptr);
        CHECK(NovaDynamicPlugin_ActiveHandleCount() == 0u);
        CHECK(!IsDllLoadedInProcess(dllA));
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 4b. Path traversal in build-manifest.json rejected before loading!
    {
        const char* travManifest =
            "\"plugins\":[{\"id\":\"evil\",\"path\":\"../plugin_a.dll\"}]";
        CHECK(WritePackageFiles(pkgDir, nullptr, travManifest, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initApp(app, script));
        WindowsColdStartState state{};
        const Result<void> res =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(res.IsErr());
        CHECK(state.loadedPluginCount == 0u);
        CHECK(NovaDynamicPlugin_ActiveHandleCount() == 0u);
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 4c. Valid multi-DLL load (default symbol + custom symbol + verified SHA-256) and reverse-order unload!
    {
        char goodManifest[2048]{};
        snprintf(goodManifest, sizeof(goodManifest),
                 "\"plugins\":["
                 "  {\"id\":\"plugin-a\",\"path\":\"plugins/plugin_a.dll\",\"sha256\":\"%s\"},"
                 "  {\"id\":\"plugin-b\",\"path\":\"plugins/plugin_b.dll\","
                 "   \"symbol\":\"nova_win32_custom_entry\",\"sha256\":\"%s\"}"
                 "]",
                 shaA, shaB);
        CHECK(WritePackageFiles(pkgDir, goodManifest, goodManifest, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initApp(app, script));
        WindowsColdStartState state{};
        const Result<void> res =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(res.IsOk());
        CHECK(state.pluginManifestPresent);
        CHECK(state.loadedPluginCount == 2u);
        CHECK(state.pluginLastStatus == NOVA_EXT_OK);
        CHECK(state.pluginSession != nullptr);
        CHECK(NovaDynamicPlugin_ActiveHandleCount() == 2u);
        CHECK(IsDllLoadedInProcess(dllA));
        CHECK(IsDllLoadedInProcess(dllB));
        CHECK(NovaExtensionHost_FindLanguage(&state.pluginSession->slots[0].host, "win32-default-plugin", 20u) !=
              nullptr);
        CHECK(NovaExtensionHost_FindLanguage(&state.pluginSession->slots[1].host, "win32-custom-plugin", 19u) !=
              nullptr);

        // Clean reverse-order unload on shutdown!
        app.Shutdown();
        WindowsPluginUnloadReport report{};
        UnloadWindowsManifestPlugins(state, &report);
        CHECK(report.unloadedCount == 2u && report.failedCount == 0u);
        CHECK(strcmp(report.unloadedIds[0], "plugin-b") == 0);
        CHECK(strcmp(report.unloadedIds[1], "plugin-a") == 0);
        CHECK(state.loadedPluginCount == 0u && state.unloadedPluginCount == 2u);
        CHECK(state.pluginSession == nullptr);
        CHECK(NovaDynamicPlugin_ActiveHandleCount() == 0u);
        CHECK(!IsDllLoadedInProcess(dllA));
        CHECK(!IsDllLoadedInProcess(dllB));

        // Second unload is idempotent.
        WindowsPluginUnloadReport report2{};
        UnloadWindowsManifestPlugins(state, &report2);
        CHECK(report2.unloadedCount == 0u && report2.failedCount == 0u);
        CHECK(dev.WaitIdle());
    }

    // 4d. Partial-failure rollback: plugin-a succeeds, plugin-b entry fails -> plugin-a automatically unloaded!
    {
        char partialFailManifest[2048]{};
        snprintf(partialFailManifest, sizeof(partialFailManifest),
                 "\"plugins\":["
                 "  {\"id\":\"plugin-a\",\"path\":\"plugins/plugin_a.dll\",\"sha256\":\"%s\"},"
                 "  {\"id\":\"plugin-b\",\"path\":\"plugins/plugin_b.dll\","
                 "   \"symbol\":\"nova_win32_failing_entry\",\"sha256\":\"%s\"}"
                 "]",
                 shaA, shaB);
        CHECK(WritePackageFiles(pkgDir, nullptr, partialFailManifest, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        CHECK(initApp(app, script));
        WindowsColdStartState state{};
        const Result<void> res =
            LoadAndWireWindowsPackagePresentation(app, StringView(pkgDir), state, heap.Context(), true);
        CHECK(res.IsErr());
        CHECK(state.loadedPluginCount == 0u);
        CHECK(state.pluginSession == nullptr);
        CHECK(NovaDynamicPlugin_ActiveHandleCount() == 0u);
        CHECK(!IsDllLoadedInProcess(dllA));
        CHECK(!IsDllLoadedInProcess(dllB));
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    // 4e. InitializeWindowsPackage failure at package.ready() cleanly unloads plugins (zero leaks!).
    {
        char readyFailManifest[2048]{};
        snprintf(readyFailManifest, sizeof(readyFailManifest),
                 "\"plugins\":[{\"id\":\"plugin-a\",\"path\":\"plugins/plugin_a.dll\",\"sha256\":\"%s\"}]",
                 shaA);
        CHECK(WritePackageFiles(pkgDir, nullptr, readyFailManifest, nullptr, heap.Context()));

        DummyScript script{};
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.scriptHost = &script;
        cfg.gameId = StringView("w4_game");
        cfg.buildId = StringView("w4-build-1");
        cfg.sessionId = 42009u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.enableUi = false;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;

        GamePackage pkg{};
        pkg.packageDir = StringView(pkgDir);
        pkg.ready = [](Runtime2DApp&) noexcept { return false; };
        pkg.error = []() noexcept { return Error{ErrorCode::InvalidState, "Wave4Test", "ready rejected", 99u}; };

        WindowsColdStartState state{};
        const WindowsStartupResult sr = InitializeWindowsPackage(
            app, cfg, pkg, state, [](Runtime2DApp& live) noexcept -> Result<void> {
                return live.SetPresentationVfxBackend({});
            });
        CHECK(sr.exitCode == 16);
        CHECK(state.loadedPluginCount == 0u);
        CHECK(NovaDynamicPlugin_ActiveHandleCount() == 0u);
        CHECK(!IsDllLoadedInProcess(dllA));
        app.Shutdown();
        CHECK(dev.WaitIdle());
    }

    DeleteFileQuiet(dllA);
    DeleteFileQuiet(dllB);
    RemoveDirQuiet(pluginsDir);

    printf("PASS TestNativeDllPluginLifecycle\n");
    return true;
}

} // namespace

int main() {
    char tempBase[384]{};
    const DWORD tempLen = GetTempPathA(static_cast<DWORD>(sizeof(tempBase)), tempBase);
    if (tempLen == 0u || tempLen >= sizeof(tempBase)) {
        fprintf(stderr, "FAIL GetTempPathA\n");
        return 1;
    }
    char rootTmpDir[512]{};
    snprintf(rootTmpDir, sizeof(rootTmpDir), "%snova_w4_win_dx12_%lu", tempBase,
             static_cast<unsigned long>(GetCurrentProcessId()));
    if (!EnsureDirUtf8(rootTmpDir)) {
        fprintf(stderr, "FAIL creating temp dir %s\n", rootTmpDir);
        return 1;
    }

    HeapAllocator heap;
    const bool ok = TestUiThemeManifestParsing() &&
                    TestPluginManifestParsingAndPathTraversal() &&
                    TestUiThemeAutoMountEndToEnd(heap, rootTmpDir) &&
                    TestNativeDllPluginLifecycle(heap, rootTmpDir);

    if (!ok) {
        return 1;
    }
    if (NovaDynamicPlugin_ActiveHandleCount() != 0u) {
        fprintf(stderr, "FAIL leaked dynamic plugin handles: %u\n",
                static_cast<unsigned>(NovaDynamicPlugin_ActiveHandleCount()));
        return 1;
    }
    if (heap.ActiveBytes() != 0u || heap.ActiveCount() != 0u) {
        fprintf(stderr, "FAIL heap leak: bytes=%zu count=%zu\n", heap.ActiveBytes(), heap.ActiveCount());
        return 1;
    }
    printf("ALL Wave 4 Windows DX12 manifest wiring tests passed (zero leaked DLL handles, zero heap leaks)\n");
    return 0;
}
