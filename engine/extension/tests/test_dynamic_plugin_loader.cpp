/* Cross-platform dynamic native plugin loader & live DLL hot-upgrade tests (zero STL). */
#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if defined(_MSC_VER)
#pragma warning(push, 3)
#endif
#include <windows.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#endif

namespace {

struct TestContext {
    uint64_t cases = 0u;
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    uint64_t failedCases = 0u;
    bool currentFailed = false;
};

#define DYN_CHECK(ctx, expr)                                                                  \
    do {                                                                                      \
        (ctx).checks += 1u;                                                                   \
        if (!(expr)) {                                                                        \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                            \
            (ctx).failures += 1u;                                                             \
            (ctx).currentFailed = true;                                                       \
        }                                                                                     \
    } while (0)

void RunCase(TestContext& ctx, const char* name, void (*fn)(TestContext&)) {
    ctx.cases += 1u;
    ctx.currentFailed = false;
    fn(ctx);
    if (ctx.currentFailed) {
        ctx.failedCases += 1u;
        printf("FAIL %s\n", name);
    } else {
        printf("PASS %s\n", name);
    }
}

#if defined(_WIN32)
bool IsWindowsModuleLoaded(const char* utf8Path) {
    if (utf8Path == nullptr) {
        return false;
    }
    const int len = static_cast<int>(strlen(utf8Path));
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path, len, nullptr, 0);
    if (wlen <= 0) {
        return false;
    }
    wchar_t* wpath = static_cast<wchar_t*>(malloc((static_cast<size_t>(wlen) + 1u) * sizeof(wchar_t)));
    if (wpath == nullptr) {
        return false;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path, len, wpath, wlen);
    wpath[wlen] = L'\0';
    HMODULE mod = GetModuleHandleW(wpath);
    free(wpath);
    return mod != nullptr;
}

bool CopyFileUtf8(const char* srcUtf8, const char* dstUtf8) {
    const int srcLen = static_cast<int>(strlen(srcUtf8));
    const int dstLen = static_cast<int>(strlen(dstUtf8));
    const int wSrcLen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, srcUtf8, srcLen, nullptr, 0);
    const int wDstLen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, dstUtf8, dstLen, nullptr, 0);
    if (wSrcLen <= 0 || wDstLen <= 0) {
        return false;
    }
    wchar_t* wSrc = static_cast<wchar_t*>(malloc((static_cast<size_t>(wSrcLen) + 1u) * sizeof(wchar_t)));
    wchar_t* wDst = static_cast<wchar_t*>(malloc((static_cast<size_t>(wDstLen) + 1u) * sizeof(wchar_t)));
    if (wSrc == nullptr || wDst == nullptr) {
        free(wSrc);
        free(wDst);
        return false;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, srcUtf8, srcLen, wSrc, wSrcLen);
    wSrc[wSrcLen] = L'\0';
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, dstUtf8, dstLen, wDst, wDstLen);
    wDst[wDstLen] = L'\0';
    const BOOL ok = CopyFileW(wSrc, wDst, FALSE);
    free(wSrc);
    free(wDst);
    return ok != FALSE;
}

void DeleteFileUtf8(const char* pathUtf8) {
    const int len = static_cast<int>(strlen(pathUtf8));
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pathUtf8, len, nullptr, 0);
    if (wlen <= 0) {
        return;
    }
    wchar_t* wpath = static_cast<wchar_t*>(malloc((static_cast<size_t>(wlen) + 1u) * sizeof(wchar_t)));
    if (wpath == nullptr) {
        return;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pathUtf8, len, wpath, wlen);
    wpath[wlen] = L'\0';
    (void)DeleteFileW(wpath);
    free(wpath);
}
#endif

#if defined(__EMSCRIPTEN__) || defined(__wasm__) || defined(NOVA_EXT_FORCE_STATIC_PLUGINS)

void TestUnsupportedPlatformFailClosed(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_IsSupported() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    NovaDynamicPluginSpec spec{};
    spec.struct_size = static_cast<uint32_t>(sizeof(spec));
    spec.library_path = "plugin.so";

    NovaDynamicLibrary lib{};
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&spec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_UNSUPPORTED);
    DYN_CHECK(ctx, diag[0] != '\0');

    NovaExtensionEntryFn entry = nullptr;
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, nullptr, &entry) == NOVA_EXT_ERR_UNSUPPORTED);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_ERR_UNSUPPORTED);

    NovaExtensionHost* host = static_cast<NovaExtensionHost*>(calloc(1u, sizeof(NovaExtensionHost)));
    DYN_CHECK(ctx, host != nullptr);
    if (host != nullptr) {
        NovaExtensionHost_Init(host);
        NovaExtensionToken token{};
        NovaExtensionHost_IssueToken(host, &token);
        NovaExtensionInitInfo info{};
        NovaExtensionHost_FillInitInfo(host, &token, &info);
        NovaExtensionHostProfile profile{};
        NovaExtensionHost_FillDefaultProfile(&profile);
        NovaPluginContract contract{};
        contract.struct_size = static_cast<uint32_t>(sizeof(contract));
        contract.min_host_abi = {1u, 0u};
        contract.max_host_abi = {1u, 0u};
        NovaNegotiationResult neg{};
        DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &contract, &spec, &lib, &neg) ==
                           NOVA_EXT_ERR_UNSUPPORTED);
        DYN_CHECK(ctx, neg.status == NOVA_EXT_ERR_UNSUPPORTED);
        NovaExtensionHost_RevokeToken(host, &token);
        free(host);
    }

    NovaExtensionSlot slot{};
    NovaExtensionHostProfile profile{};
    NovaExtensionHost_FillDefaultProfile(&profile);
    NovaExtensionIdentity id{1u, 0u, 1u,
                             "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaPluginContract contract{};
    contract.struct_size = static_cast<uint32_t>(sizeof(contract));
    contract.min_host_abi = {1u, 0u};
    contract.max_host_abi = {1u, 0u};
    NovaUpgradeResult upg{};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &id, &contract, &spec, &id, nullptr, 0u,
                                                  1u, nullptr) == NOVA_EXT_ERR_UNSUPPORTED);
    DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &id, &contract, &spec, &id, 2u, nullptr,
                                                   nullptr, nullptr, &upg) == NOVA_EXT_ERR_UNSUPPORTED);
    DYN_CHECK(ctx, upg.status == NOVA_EXT_ERR_UNSUPPORTED && upg.rolled_back == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
}

#else

#ifndef NOVA_TEST_PLUGIN_V1_PATH
#error "NOVA_TEST_PLUGIN_V1_PATH must be defined for native dynamic loader tests"
#endif
#ifndef NOVA_TEST_PLUGIN_V2_PATH
#error "NOVA_TEST_PLUGIN_V2_PATH must be defined for native dynamic loader tests"
#endif

static constexpr char kPluginV1Path[] = NOVA_TEST_PLUGIN_V1_PATH;
static constexpr char kPluginV2Path[] = NOVA_TEST_PLUGIN_V2_PATH;
static constexpr NovaExtensionIdentity kHostIdentity11 = {
    1u, 1u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
static constexpr NovaExtensionIdentity kPluginIdentity10 = {
    1u, 0u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
static constexpr NovaExtensionIdentity kPluginIdentity11 = {
    1u, 1u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};

struct ValidatorState {
    uint32_t calls = 0u;
    bool reject = false;
    char observedPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
};

int32_t TestPreLoadValidator(const char* libraryPath, uint32_t libraryPathLen, void* userData,
                             char* outDiag, uint32_t diagCap) {
    ValidatorState* st = static_cast<ValidatorState*>(userData);
    if (st != nullptr) {
        st->calls += 1u;
        const uint32_t copyLen =
            libraryPathLen < NOVA_DYNAMIC_PATH_CAPACITY - 1u ? libraryPathLen : NOVA_DYNAMIC_PATH_CAPACITY - 1u;
        if (copyLen > 0u && libraryPath != nullptr) {
            memcpy(st->observedPath, libraryPath, copyLen);
        }
        st->observedPath[copyLen] = '\0';
        if (st->reject) {
            static constexpr char kMsg[] = "sha256 signature mismatch";
            if (outDiag != nullptr && diagCap > 0u) {
                const size_t n = sizeof(kMsg) - 1u < diagCap - 1u ? sizeof(kMsg) - 1u : diagCap - 1u;
                memcpy(outDiag, kMsg, n);
                outDiag[n] = '\0';
            }
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }
    }
    return NOVA_EXT_OK;
}

void TestNegativeOpenSymbolAndValidator(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_IsSupported() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    NovaDynamicLibrary lib{};
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};

    /* 1. Short struct_size rejection */
    NovaDynamicPluginSpec shortSpec{};
    shortSpec.struct_size = 8u;
    shortSpec.library_path = kPluginV1Path;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&shortSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_SHORT_STRUCT);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 2. Missing file rejection */
    NovaDynamicPluginSpec missingSpec{};
    missingSpec.struct_size = static_cast<uint32_t>(sizeof(missingSpec));
    missingSpec.library_path = "C:/nonexistent_nova_plugin_9f3a1c/missing_plugin.dll";
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&missingSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_NOT_FOUND);
    DYN_CHECK(ctx, diag[0] != '\0');
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 3. Invalid UTF-8 path rejection */
    const char badUtf8[6] = {'b', 'a', 'd', '\xFF', '\xFE', '\0'};
    NovaDynamicPluginSpec badUtf8Spec{};
    badUtf8Spec.struct_size = static_cast<uint32_t>(sizeof(badUtf8Spec));
    badUtf8Spec.library_path = badUtf8;
    badUtf8Spec.library_path_len = 5u;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&badUtf8Spec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_INVALID_ENCODING);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 4. Pre-load validator rejects BEFORE OS LoadLibrary/dlopen */
    ValidatorState val{};
    val.reject = true;
    NovaDynamicPluginSpec gatedSpec{};
    gatedSpec.struct_size = static_cast<uint32_t>(sizeof(gatedSpec));
    gatedSpec.library_path = kPluginV1Path;
    gatedSpec.validate_pre_load = TestPreLoadValidator;
    gatedSpec.validator_user_data = &val;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&gatedSpec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);
    DYN_CHECK(ctx, val.calls == 1u);
    DYN_CHECK(ctx, strcmp(val.observedPath, kPluginV1Path) == 0);
    DYN_CHECK(ctx, strstr(diag, "sha256 signature mismatch") != nullptr);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
#endif

    /* 5. Validator accepts -> open succeeds -> missing symbol rejected -> clean close */
    val.reject = false;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&gatedSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_OK);
    DYN_CHECK(ctx, val.calls == 2u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    NovaExtensionEntryFn entry = nullptr;
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, "nova_symbol_does_not_exist", &entry) ==
                       NOVA_EXT_ERR_MISSING_SYMBOL);
    DYN_CHECK(ctx, entry == nullptr);
    DYN_CHECK(ctx, strstr(NovaDynamicPlugin_Diagnostic(&lib), "nova_symbol_does_not_exist") != nullptr);

    /* Custom symbol alias resolves cleanly */
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, "nova_plugin_custom_entry", &entry) == NOVA_EXT_OK);
    DYN_CHECK(ctx, entry != nullptr);

    /* Double-open into already-open handle rejected */
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&gatedSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_INVALID_STATE);

    /* Close & double-close rejection */
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_ERR_INVALID_STATE);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
#endif
}

void TestLoadIntoHostNegotiatedAndUtf8Path(TestContext& ctx) {
    NovaExtensionHost* host = static_cast<NovaExtensionHost*>(calloc(1u, sizeof(NovaExtensionHost)));
    DYN_CHECK(ctx, host != nullptr);
    if (host == nullptr) {
        return;
    }
    NovaExtensionHost_Init(host);
    NovaExtensionToken token{};
    DYN_CHECK(ctx, NovaExtensionHost_IssueToken(host, &token) == &token);

    NovaExtensionInitInfo info{};
    NovaExtensionHost_FillInitInfo(host, &token, &info);

    NovaExtensionHostProfile profile{};
    NovaExtensionHost_FillDefaultProfile(&profile);
    profile.host_abi = {1u, 1u};
    profile.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS | NOVA_EXT_OPT_FEAT_STRICT_SANDBOX;

    NovaPluginContract contract{};
    contract.struct_size = static_cast<uint32_t>(sizeof(contract));
    contract.min_host_abi = {1u, 0u};
    contract.max_host_abi = {1u, 2u};
    contract.required_capabilities = NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_DOMAIN_ALLOC;
    contract.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS | NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT;

    /* 1. Missing symbol through LoadIntoHost closes OS handle immediately */
    NovaDynamicPluginSpec badSymSpec{};
    badSymSpec.struct_size = static_cast<uint32_t>(sizeof(badSymSpec));
    badSymSpec.library_path = kPluginV1Path;
    badSymSpec.entry_symbol = "definitely_missing_entry";
    NovaDynamicLibrary lib{};
    NovaNegotiationResult neg{};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &contract, &badSymSpec, &lib, &neg) ==
                       NOVA_EXT_ERR_MISSING_SYMBOL);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 2. Incompatible ABI major closes OS handle immediately */
    NovaPluginContract badAbiContract = contract;
    badAbiContract.min_host_abi = {2u, 0u};
    badAbiContract.max_host_abi = {2u, 0u};
    NovaDynamicPluginSpec goodSpec{};
    goodSpec.struct_size = static_cast<uint32_t>(sizeof(goodSpec));
    goodSpec.library_path = kPluginV1Path;
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &badAbiContract, &goodSpec, &lib,
                                                  &neg) == NOVA_EXT_ERR_ABI_MAJOR_MISMATCH);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 2b. Unsupported ABI minor range closes OS handle immediately */
    NovaPluginContract badRangeContract = contract;
    badRangeContract.min_host_abi = {1u, 2u};
    badRangeContract.max_host_abi = {1u, 3u};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &badRangeContract, &goodSpec, &lib,
                                                  &neg) == NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 3. Missing required capability closes OS handle immediately */
    NovaPluginContract missingCapContract = contract;
    missingCapContract.required_capabilities |= NOVA_HOST_CAP_TELEMETRY;
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &missingCapContract, &goodSpec, &lib,
                                                  &neg) == NOVA_EXT_ERR_CAPABILITY_MISSING);
    DYN_CHECK(ctx, (neg.missing_capabilities & NOVA_HOST_CAP_TELEMETRY) != 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 4. Valid negotiated load -> invokes DLL symbol & verifies ABI 1.1 + feature intersection */
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &contract, &goodSpec, &lib, &neg) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, neg.negotiated_abi.major == 1u && neg.negotiated_abi.minor == 1u);
    DYN_CHECK(ctx, neg.negotiated_optional_features == NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);

    const NovaLanguageTableV1* table = NovaExtensionHost_FindLanguage(host, "dyn-plugin", 10u);
    DYN_CHECK(ctx, table != nullptr);
    if (table != nullptr) {
        void* inst = table->create(table->user_data);
        DYN_CHECK(ctx, inst != nullptr);
        DYN_CHECK(ctx, NovaExtensionHost_ActiveAllocCount(host) == 1u);
        if (inst != nullptr) {
            NovaValue arg{};
            arg.kind = NOVA_VALUE_KIND_INT64;
            arg.int_value = 35;
            NovaValue res{};
            DYN_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, &arg, 1u, &res) == NOVA_EXT_OK);
            DYN_CHECK(ctx, res.kind == NOVA_VALUE_KIND_INT64 && res.int_value == 35);

            NovaValue abiMinor{};
            DYN_CHECK(ctx, table->get(inst, table->user_data, "abi_minor", 9u, &abiMinor) == NOVA_EXT_OK);
            DYN_CHECK(ctx, abiMinor.int_value == 1);

            NovaValue feat{};
            DYN_CHECK(ctx, table->get(inst, table->user_data, "host_features", 13u, &feat) == NOVA_EXT_OK);
            DYN_CHECK(ctx, feat.int_value == static_cast<int64_t>(NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS));

            table->destroy(inst, table->user_data);
            DYN_CHECK(ctx, NovaExtensionHost_ActiveAllocCount(host) == 0u);
        }
    }

    DYN_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(host, "dyn-plugin", 10u) == NOVA_EXT_OK);
    NovaExtensionHost_RevokeToken(host, &token);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));

    /* 5. Real Windows UTF-8 -> UTF-16 LoadLibraryW check using a non-ASCII UTF-8 DLL copy */
    char utf8DllPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
    const char* lastSlash = strrchr(kPluginV1Path, '/');
    const char* lastBack = strrchr(kPluginV1Path, '\\');
    const char* sep = lastSlash > lastBack ? lastSlash : lastBack;
    if (sep != nullptr) {
        const size_t dirLen = static_cast<size_t>(sep - kPluginV1Path + 1);
        /* "nova_plugin_测试_v1.dll" encoded in UTF-8 */
        static constexpr char kUtf8Name[] = "nova_plugin_\xE6\xB5\x8B\xE8\xAF\x95_v1.dll";
        if (dirLen + sizeof(kUtf8Name) < sizeof(utf8DllPath)) {
            memcpy(utf8DllPath, kPluginV1Path, dirLen);
            memcpy(utf8DllPath + dirLen, kUtf8Name, sizeof(kUtf8Name));
            if (CopyFileUtf8(kPluginV1Path, utf8DllPath)) {
                NovaDynamicPluginSpec utf8Spec{};
                utf8Spec.struct_size = static_cast<uint32_t>(sizeof(utf8Spec));
                utf8Spec.library_path = utf8DllPath;
                NovaDynamicLibrary utf8Lib{};
                char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
                DYN_CHECK(ctx, NovaDynamicPlugin_Open(&utf8Spec, &utf8Lib, diag, sizeof(diag)) == NOVA_EXT_OK);
                DYN_CHECK(ctx, IsWindowsModuleLoaded(utf8DllPath));
                NovaExtensionEntryFn utf8Entry = nullptr;
                DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&utf8Lib, nullptr, &utf8Entry) == NOVA_EXT_OK);
                DYN_CHECK(ctx, utf8Entry != nullptr);
                DYN_CHECK(ctx, NovaDynamicPlugin_Close(&utf8Lib) == NOVA_EXT_OK);
                DYN_CHECK(ctx, !IsWindowsModuleLoaded(utf8DllPath));
                DeleteFileUtf8(utf8DllPath);
            }
        }
    }
#endif
    free(host);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
}

void TestLiveDllHotUpgradeAndRollback(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    NovaExtensionSlot slot{};
    NovaExtensionHostProfile profile{};
    NovaExtensionHost_FillDefaultProfile(&profile);
    profile.host_abi = {1u, 1u};
    profile.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS;

    NovaPluginContract contract{};
    contract.struct_size = static_cast<uint32_t>(sizeof(contract));
    contract.min_host_abi = {1u, 0u};
    contract.max_host_abi = {1u, 2u};
    contract.required_capabilities =
        NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_DOMAIN_ALLOC | NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE;
    contract.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS;

    NovaDynamicPluginSpec v1Spec{};
    v1Spec.struct_size = static_cast<uint32_t>(sizeof(v1Spec));
    v1Spec.library_path = kPluginV1Path;

    NovaExtensionState initState{};
    initState.language = "dyn-plugin";
    initState.language_length = 10u;
    initState.bytes = nullptr;
    initState.size = 0u;

    /* 1. Load real v1 DLL into NovaExtensionSlot */
    NovaNegotiationResult loadNeg{};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &kHostIdentity11, &contract, &v1Spec,
                                                  &kPluginIdentity10, &initState, 1u, 1u, &loadNeg) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* Mutate v1 live instance state: score=42, counter=1, name="hero" */
    NovaExtensionLease lease{};
    DYN_CHECK(ctx, NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
    NovaValue arg{};
    NovaValue out{};
    arg.kind = NOVA_VALUE_KIND_INT64;
    arg.int_value = 42;
    DYN_CHECK(ctx, lease.table->call(lease.instance, lease.table->user_data, "add_score", 9u, &arg, 1u,
                                     &out) == NOVA_EXT_OK);
    DYN_CHECK(ctx, out.int_value == 42);

    NovaValue nameVal{};
    nameVal.kind = NOVA_VALUE_KIND_STRING;
    nameVal.string_data = "hero";
    nameVal.string_length = 4u;
    DYN_CHECK(ctx, lease.table->set(lease.instance, lease.table->user_data, "name", 4u, &nameVal) ==
                       NOVA_EXT_OK);

    arg.int_value = 8;
    DYN_CHECK(ctx, lease.table->call(lease.instance, lease.table->user_data, "compute", 7u, &arg, 1u,
                                     &out) == NOVA_EXT_OK);
    DYN_CHECK(ctx, out.int_value == 50); /* v1: 42 + 8 */

    /* 2. Upgrade blocked while lease is active -> v2 DLL closed immediately, v1 stays live */
    NovaDynamicPluginSpec v2Spec{};
    v2Spec.struct_size = static_cast<uint32_t>(sizeof(v2Spec));
    v2Spec.library_path = kPluginV2Path;
    NovaUpgradeResult busyResult{};
    DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract, &v2Spec,
                                                   &kPluginIdentity11, 2u, nullptr, nullptr, nullptr,
                                                   &busyResult) == NOVA_EXT_ERR_INVALID_STATE);
    DYN_CHECK(ctx, busyResult.rolled_back == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    DYN_CHECK(ctx, NovaExtension_Return(&lease) == NOVA_EXT_OK);

    /* 3. Failed v2 DLL upgrade (restore fails inside v2 DLL) -> atomic rollback, v2 closed, v1 stays live */
    NovaDynamicPluginSpec failRestoreSpec = v2Spec;
    failRestoreSpec.entry_symbol = "nova_plugin_failing_restore_entry";
    NovaUpgradeResult failRestoreRes{};
    DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract,
                                                   &failRestoreSpec, &kPluginIdentity11, 3u, nullptr,
                                                   nullptr, nullptr, &failRestoreRes) ==
                       NOVA_EXT_ERR_UPGRADE_IMPORT_FAILED);
    DYN_CHECK(ctx, failRestoreRes.rolled_back == 1u);
    DYN_CHECK(ctx, failRestoreRes.final_phase == NOVA_UPGRADE_PHASE_ROLLED_BACK);
    DYN_CHECK(ctx, failRestoreRes.cause_status == NOVA_EXT_ERR_INVALID_ENCODING);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* 4. Failed v2 DLL upgrade (entry itself fails) -> atomic rollback, v2 closed, v1 stays live */
    NovaDynamicPluginSpec failEntrySpec = v2Spec;
    failEntrySpec.entry_symbol = "nova_plugin_failing_entry";
    NovaUpgradeResult failEntryRes{};
    DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract,
                                                   &failEntrySpec, &kPluginIdentity11, 4u, nullptr, nullptr,
                                                   nullptr, &failEntryRes) == NOVA_EXT_ERR_INVALID_STATE);
    DYN_CHECK(ctx, failEntryRes.rolled_back == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* Verify v1 DLL is completely intact after both rollbacks and can still accept mutations */
    memset(&lease, 0, sizeof(lease));
    DYN_CHECK(ctx, NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "version", 7u, &out) ==
                       NOVA_EXT_OK &&
                       out.int_value == 1);
    arg.int_value = 10;
    DYN_CHECK(ctx, lease.table->call(lease.instance, lease.table->user_data, "add_score", 9u, &arg, 1u,
                                     &out) == NOVA_EXT_OK &&
                       out.int_value == 52);
    DYN_CHECK(ctx, NovaExtension_Return(&lease) == NOVA_EXT_OK);

    /* 5. Live v1 -> v2 state-preserving DLL hot-upgrade succeeds; old v1 DLL closed ONLY after commit */
    NovaUpgradeResult okRes{};
    DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract, &v2Spec,
                                                   &kPluginIdentity11, 5u, nullptr, nullptr, nullptr,
                                                   &okRes) == NOVA_EXT_OK);
    DYN_CHECK(ctx, okRes.final_phase == NOVA_UPGRADE_PHASE_COMMITTED);
    DYN_CHECK(ctx, okRes.exported_count == 1u && okRes.imported_count == 1u && okRes.rolled_back == 0u);
    DYN_CHECK(ctx, okRes.cleanup_status == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* Verify v2 DLL is live with preserved v1 state + upgraded v2 logic */
    memset(&lease, 0, sizeof(lease));
    DYN_CHECK(ctx, NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "version", 7u, &out) ==
                       NOVA_EXT_OK &&
                       out.int_value == 2);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "score", 5u, &out) ==
                       NOVA_EXT_OK &&
                       out.int_value == 52);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "counter", 7u, &out) ==
                       NOVA_EXT_OK &&
                       out.int_value == 2);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "migrated", 8u, &out) ==
                       NOVA_EXT_OK &&
                       out.int_value == 1);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "bonus", 5u, &out) ==
                       NOVA_EXT_OK &&
                       out.int_value == 100);
    DYN_CHECK(ctx, lease.table->get(lease.instance, lease.table->user_data, "name", 4u, &out) ==
                       NOVA_EXT_OK &&
                       out.kind == NOVA_VALUE_KIND_STRING && out.string_length == 4u &&
                       memcmp(out.string_data, "hero", 4u) == 0);
    arg.int_value = 8;
    DYN_CHECK(ctx, lease.table->call(lease.instance, lease.table->user_data, "compute", 7u, &arg, 1u,
                                     &out) == NOVA_EXT_OK &&
                       out.int_value == 160); /* v2: 52 + 100 + 8 */
    DYN_CHECK(ctx, NovaExtension_Return(&lease) == NOVA_EXT_OK);

    /* 6. Clean unload closes v2 DLL handle with zero OS handle leaks */
    DYN_CHECK(ctx, NovaExtension_Unload(&slot) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
}

#endif

} // namespace

int main() {
    TestContext ctx;
    printf("NOVA_DYNAMIC_PLUGIN_LOADER_TESTS start\n");
#if defined(__EMSCRIPTEN__) || defined(__wasm__) || defined(NOVA_EXT_FORCE_STATIC_PLUGINS)
    RunCase(ctx, "DYN-WASM-01 fail-closed NOVA_EXT_ERR_UNSUPPORTED on static/WASM",
            TestUnsupportedPlatformFailClosed);
#else
    RunCase(ctx, "DYN-01 missing file, invalid UTF-8, bad symbol, pre-load validator and close",
            TestNegativeOpenSymbolAndValidator);
    RunCase(ctx, "DYN-02 real OS DLL load, ABI range negotiation, symbol call and UTF-8 path",
            TestLoadIntoHostNegotiatedAndUtf8Path);
    RunCase(ctx, "DYN-03 live v1->v2 state-preserving DLL hot-upgrade, rollback and zero-leak unload",
            TestLiveDllHotUpgradeAndRollback);
#endif
    printf("NOVA_DYNAMIC_PLUGIN_LOADER_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures),
           static_cast<unsigned long long>(ctx.failedCases));
    if (ctx.failures == 0u) {
        printf("NOVA_DYNAMIC_PLUGIN_LOADER_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_DYNAMIC_PLUGIN_LOADER_TESTS FAIL\n");
    return 1;
}
