/* Cross-platform dynamic native plugin loader, security boundaries & live DLL hot-upgrade tests (zero STL). */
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

#if defined(__EMSCRIPTEN__) || defined(__wasm__) || defined(NOVA_EXT_FORCE_STATIC_PLUGINS)

void TestUnsupportedPlatformFailClosed(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_IsSupported() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("any", 3u) == 0u);

    /* Path validation still enforces security boundaries even on static/WASM builds. */
    char pathDiag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_ValidatePath("../evil.so", 0u, 0u, pathDiag, sizeof(pathDiag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);
    DYN_CHECK(ctx, NovaDynamicPlugin_ValidatePath("\\\\server\\share\\evil.dll", 0u, 0u, pathDiag,
                                                  sizeof(pathDiag)) == NOVA_EXT_ERR_VALIDATION_FAILED);
    DYN_CHECK(ctx, NovaDynamicPlugin_ValidatePath("/abs/plugin.so", 0u, 1u, pathDiag, sizeof(pathDiag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);
    DYN_CHECK(ctx, NovaDynamicPlugin_ValidatePath("plugins/ok.so", 0u, 1u, pathDiag, sizeof(pathDiag)) ==
                       NOVA_EXT_OK);

    char hex[65]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_ComputeFileSha256("plugin.so", hex, pathDiag, sizeof(pathDiag)) ==
                       NOVA_EXT_ERR_UNSUPPORTED);
    DYN_CHECK(ctx, hex[0] == '\0');

    NovaDynamicPluginSpec spec{};
    spec.struct_size = static_cast<uint32_t>(sizeof(spec));
    spec.library_path = "plugin.so";

    NovaDynamicLibrary lib{};
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&spec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_UNSUPPORTED);
    DYN_CHECK(ctx, diag[0] != '\0');

    NovaProcFn proc = nullptr;
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveProc(&lib, nullptr, &proc) == NOVA_EXT_ERR_UNSUPPORTED);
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
    DYN_CHECK(ctx, upg.final_phase == NOVA_UPGRADE_PHASE_ROLLED_BACK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
}

#else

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

bool WriteBytesFileUtf8(const char* pathUtf8, const uint8_t* data, size_t size) {
    const int len = static_cast<int>(strlen(pathUtf8));
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pathUtf8, len, nullptr, 0);
    if (wlen <= 0) {
        return false;
    }
    wchar_t* wpath = static_cast<wchar_t*>(malloc((static_cast<size_t>(wlen) + 1u) * sizeof(wchar_t)));
    if (wpath == nullptr) {
        return false;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pathUtf8, len, wpath, wlen);
    wpath[wlen] = L'\0';
    HANDLE h = CreateFileW(wpath, GENERIC_WRITE, 0u, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool ok = true;
    if (size > 0u && data != nullptr) {
        DWORD written = 0u;
        ok = WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr) != FALSE &&
             static_cast<size_t>(written) == size;
    }
    CloseHandle(h);
    return ok;
}
#else
bool WriteBytesFileUtf8(const char* pathUtf8, const uint8_t* data, size_t size) {
    FILE* f = fopen(pathUtf8, "wb");
    if (f == nullptr) {
        return false;
    }
    bool ok = true;
    if (size > 0u && data != nullptr) {
        ok = fwrite(data, 1u, size, f) == size;
    }
    fclose(f);
    return ok;
}

void DeleteFileUtf8(const char* pathUtf8) {
    (void)remove(pathUtf8);
}
#endif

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
static constexpr NovaExtensionIdentity kPluginIdentityBadSha = {
    1u, 1u, 1u, "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"};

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

bool SplitDirAndBasename(const char* fullPath, char* outDir, size_t dirCap, char* outBase,
                         size_t baseCap) {
    if (fullPath == nullptr || outDir == nullptr || outBase == nullptr) {
        return false;
    }
    const char* lastSlash = strrchr(fullPath, '/');
    const char* lastBack = strrchr(fullPath, '\\');
    const char* sep = lastSlash > lastBack ? lastSlash : lastBack;
    if (sep == nullptr || sep == fullPath) {
        return false;
    }
    const size_t dirLen = static_cast<size_t>(sep - fullPath);
    const size_t baseLen = strlen(sep + 1);
    if (dirLen == 0u || dirLen >= dirCap || baseLen == 0u || baseLen >= baseCap) {
        return false;
    }
    memcpy(outDir, fullPath, dirLen);
    outDir[dirLen] = '\0';
    memcpy(outBase, sep + 1, baseLen + 1u);
    return true;
}

bool MakeSiblingPath(const char* refPath, const char* fileName, char* outPath, size_t outCap) {
    char dir[NOVA_DYNAMIC_PATH_CAPACITY]{};
    char base[NOVA_DYNAMIC_PATH_CAPACITY]{};
    if (!SplitDirAndBasename(refPath, dir, sizeof(dir), base, sizeof(base))) {
        return false;
    }
    const int n = snprintf(outPath, outCap, "%s/%s", dir, fileName);
    return n > 0 && static_cast<size_t>(n) < outCap;
}

int32_t FailingExportCallback(const NovaLanguageTableV1*, void*, const char*, uint32_t, uint8_t*,
                              uint32_t, uint32_t*, void*) {
    return NOVA_EXT_ERR_INVALID_STATE;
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

    /* 1b. Legacy prefix struct_size == NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE succeeds cleanly */
    NovaDynamicPluginSpec legacySpec{};
    legacySpec.struct_size = static_cast<uint32_t>(NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE);
    legacySpec.library_path = kPluginV1Path;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&legacySpec, &lib, diag, sizeof(diag)) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 1c. Unknown flag bits rejected */
    NovaDynamicPluginSpec badFlagSpec{};
    badFlagSpec.struct_size = static_cast<uint32_t>(sizeof(badFlagSpec));
    badFlagSpec.library_path = kPluginV1Path;
    badFlagSpec.flags = (1u << 30);
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&badFlagSpec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_INVALID_ARGUMENT);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 2. Missing file rejection */
    NovaDynamicPluginSpec missingSpec{};
    missingSpec.struct_size = static_cast<uint32_t>(sizeof(missingSpec));
    missingSpec.library_path = "C:/nonexistent_nova_plugin_9f3a1c/missing_plugin.dll";
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&missingSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_NOT_FOUND);
    DYN_CHECK(ctx, diag[0] != '\0');
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 2b. Empty (0-byte) & truncated/corrupt binary file rejection with 0 leaks */
    char emptyPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
    char truncPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
    if (MakeSiblingPath(kPluginV1Path, "nova_r5_empty_test.dll", emptyPath, sizeof(emptyPath))) {
        DYN_CHECK(ctx, WriteBytesFileUtf8(emptyPath, nullptr, 0u));
        NovaDynamicPluginSpec emptySpec{};
        emptySpec.struct_size = static_cast<uint32_t>(sizeof(emptySpec));
        emptySpec.library_path = emptyPath;
        DYN_CHECK(ctx, NovaDynamicPlugin_Open(&emptySpec, &lib, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_LOAD_FAILED);
        DYN_CHECK(ctx, diag[0] != '\0');
        DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
        DeleteFileUtf8(emptyPath);
    }
    if (MakeSiblingPath(kPluginV1Path, "nova_r5_truncated_test.dll", truncPath, sizeof(truncPath))) {
        const uint8_t truncBytes[32] = {'M', 'Z', 0x90, 0x00, 0x03, 0x00, 0x00, 0x00,
                                        0x04, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00,
                                        0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04,
                                        0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C};
        DYN_CHECK(ctx, WriteBytesFileUtf8(truncPath, truncBytes, sizeof(truncBytes)));
        NovaDynamicPluginSpec truncSpec{};
        truncSpec.struct_size = static_cast<uint32_t>(sizeof(truncSpec));
        truncSpec.library_path = truncPath;
        DYN_CHECK(ctx, NovaDynamicPlugin_Open(&truncSpec, &lib, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_LOAD_FAILED);
        DYN_CHECK(ctx, diag[0] != '\0');
        DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
        DeleteFileUtf8(truncPath);
    }

    /* 2c. Directory path rejected before OS loader */
    char binDir[NOVA_DYNAMIC_PATH_CAPACITY]{};
    char binBase[NOVA_DYNAMIC_PATH_CAPACITY]{};
    if (SplitDirAndBasename(kPluginV1Path, binDir, sizeof(binDir), binBase, sizeof(binBase))) {
        NovaDynamicPluginSpec dirSpec{};
        dirSpec.struct_size = static_cast<uint32_t>(sizeof(dirSpec));
        dirSpec.library_path = binDir;
        DYN_CHECK(ctx, NovaDynamicPlugin_Open(&dirSpec, &lib, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_LOAD_FAILED);
        DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    }

    /* 3. Invalid UTF-8, embedded NUL, and bogus huge length bounds rejected */
    const char badUtf8[6] = {'b', 'a', 'd', '\xFF', '\xFE', '\0'};
    NovaDynamicPluginSpec badUtf8Spec{};
    badUtf8Spec.struct_size = static_cast<uint32_t>(sizeof(badUtf8Spec));
    badUtf8Spec.library_path = badUtf8;
    badUtf8Spec.library_path_len = 5u;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&badUtf8Spec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_INVALID_ENCODING);

    const char nulPath[8] = {'a', 'b', '\0', 'c', '.', 'd', 'l', 'l'};
    NovaDynamicPluginSpec nulSpec{};
    nulSpec.struct_size = static_cast<uint32_t>(sizeof(nulSpec));
    nulSpec.library_path = nulPath;
    nulSpec.library_path_len = 8u;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&nulSpec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_INVALID_ENCODING);

    NovaDynamicPluginSpec hugeLenSpec{};
    hugeLenSpec.struct_size = static_cast<uint32_t>(sizeof(hugeLenSpec));
    hugeLenSpec.library_path = "a.dll";
    hugeLenSpec.library_path_len = 0xFFFFFFFFu;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&hugeLenSpec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_INVALID_ARGUMENT);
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

    /* 5. Validator accepts -> open succeeds -> missing/invalid symbol rejected -> clean close */
    val.reject = false;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&gatedSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_OK);
    DYN_CHECK(ctx, val.calls == 2u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    NovaExtensionEntryFn entry = nullptr;
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, "nova_symbol_does_not_exist", &entry) ==
                       NOVA_EXT_ERR_MISSING_SYMBOL);
    DYN_CHECK(ctx, entry == nullptr);
    DYN_CHECK(ctx, strstr(NovaDynamicPlugin_Diagnostic(&lib), "nova_symbol_does_not_exist") != nullptr);

    /* Malformed C identifier symbol rejected */
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, "123_invalid_sym", &entry) ==
                       NOVA_EXT_ERR_INVALID_ARGUMENT);
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, "bad-sym-name", &entry) ==
                       NOVA_EXT_ERR_INVALID_ARGUMENT);

    /* Custom symbol alias resolves cleanly */
    DYN_CHECK(ctx, NovaDynamicPlugin_ResolveEntry(&lib, "nova_plugin_custom_entry", &entry) == NOVA_EXT_OK);
    DYN_CHECK(ctx, entry != nullptr);

    /* Double-open into already-open handle rejected without corrupting existing handle */
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&gatedSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_ERR_INVALID_STATE);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);

    /* Close & double-close rejection */
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_ERR_INVALID_STATE);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
#endif
}

void TestPathSecurityTraversalUncAndRelativeConfinement(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    NovaDynamicLibrary lib{};
    ValidatorState val{};

    /* 1. Unconditionally forbidden paths: traversal ('..'), UNC, Windows device paths, ADS, drive-relative, control chars */
    const char* forbiddenAlways[] = {
        "..",
        "../evil.dll",
        "..\\evil.dll",
        "plugins/../../evil.dll",
        "plugins\\..\\evil.dll",
        "C:/plugins/../evil.dll",
        "/usr/local/../evil.so",
        "plugins/..",
        "\\\\server\\share\\evil.dll",
        "//server/share/evil.dll",
        "/\\server\\share\\evil.dll",
        "\\\\?\\C:\\Windows\\System32\\kernel32.dll",
        "\\\\.\\pipe\\evil_plugin",
        "\\??\\C:\\evil.dll",
        "C:relative_drive.dll",
        "C:/plugins/plugin.dll:hidden_ads",
        "plugins/plugin.dll:stream",
        "plugins/bad\nname.dll",
        "plugins/bad\tname.dll",
        "plugins/trailing/",
        "plugins/trailing\\",
    };
    for (size_t i = 0u; i < sizeof(forbiddenAlways) / sizeof(forbiddenAlways[0]); ++i) {
        DYN_CHECK(ctx, NovaDynamicPlugin_ValidatePath(forbiddenAlways[i], 0u, 0u, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_VALIDATION_FAILED);
        DYN_CHECK(ctx, diag[0] != '\0');

        NovaDynamicPluginSpec spec{};
        spec.struct_size = static_cast<uint32_t>(sizeof(spec));
        spec.library_path = forbiddenAlways[i];
        spec.validate_pre_load = TestPreLoadValidator;
        spec.validator_user_data = &val;
        DYN_CHECK(ctx, NovaDynamicPlugin_Open(&spec, &lib, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_VALIDATION_FAILED);
    }
    /* Path security MUST fail BEFORE calling validate_pre_load or OS loader. */
    DYN_CHECK(ctx, val.calls == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 2. Absolute / drive-qualified / dot / empty-segment paths rejected when relative path is required */
    const char* forbiddenWhenRelative[] = {
        "/etc/evil.so",
        "\\Windows\\System32\\evil.dll",
        "C:/plugins/v1.dll",
        "C:\\plugins\\v1.dll",
        "./plugin.dll",
        "plugins/./plugin.dll",
        "plugins//plugin.dll",
        kPluginV1Path,
    };
    for (size_t i = 0u; i < sizeof(forbiddenWhenRelative) / sizeof(forbiddenWhenRelative[0]); ++i) {
        DYN_CHECK(ctx, NovaDynamicPlugin_ValidatePath(forbiddenWhenRelative[i], 0u, 1u, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_VALIDATION_FAILED);

        NovaDynamicPluginSpec relSpec{};
        relSpec.struct_size = static_cast<uint32_t>(sizeof(relSpec));
        relSpec.library_path = forbiddenWhenRelative[i];
        relSpec.flags = NOVA_DYNAMIC_FLAG_REQUIRE_RELATIVE_PATH;
        relSpec.validate_pre_load = TestPreLoadValidator;
        relSpec.validator_user_data = &val;
        DYN_CHECK(ctx, NovaDynamicPlugin_Open(&relSpec, &lib, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_VALIDATION_FAILED);
    }
    DYN_CHECK(ctx, val.calls == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 3. base_dir confinement: rejects absolute/traversal library_path and unsafe base_dir, accepts valid relative name */
    char binDir[NOVA_DYNAMIC_PATH_CAPACITY]{};
    char v1Base[NOVA_DYNAMIC_PATH_CAPACITY]{};
    DYN_CHECK(ctx, SplitDirAndBasename(kPluginV1Path, binDir, sizeof(binDir), v1Base, sizeof(v1Base)));

    NovaDynamicPluginSpec absWithBase{};
    absWithBase.struct_size = static_cast<uint32_t>(sizeof(absWithBase));
    absWithBase.base_dir = binDir;
    absWithBase.library_path = kPluginV1Path; /* absolute rejected when base_dir expects relative */
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&absWithBase, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);

    NovaDynamicPluginSpec badBaseSpec{};
    badBaseSpec.struct_size = static_cast<uint32_t>(sizeof(badBaseSpec));
    badBaseSpec.base_dir = "\\\\server\\share\\plugins";
    badBaseSpec.library_path = v1Base;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&badBaseSpec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);

    NovaDynamicPluginSpec okBaseSpec{};
    okBaseSpec.struct_size = static_cast<uint32_t>(sizeof(okBaseSpec));
    okBaseSpec.base_dir = binDir;
    okBaseSpec.library_path = v1Base;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&okBaseSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
}

void TestSha256IntegrityBoundary(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    char hex[65]{};

    /* 1. FIPS 180-4 known-answer check ("abc") */
    char katPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
    if (MakeSiblingPath(kPluginV1Path, "nova_r5_sha_kat.bin", katPath, sizeof(katPath))) {
        const uint8_t abc[3] = {'a', 'b', 'c'};
        DYN_CHECK(ctx, WriteBytesFileUtf8(katPath, abc, sizeof(abc)));
        DYN_CHECK(ctx, NovaDynamicPlugin_ComputeFileSha256(katPath, hex, diag, sizeof(diag)) == NOVA_EXT_OK);
        DYN_CHECK(ctx, strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
        DeleteFileUtf8(katPath);
    }

    /* 2. Compute real SHA-256 of v1 DLL */
    char v1Sha[65]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_ComputeFileSha256(kPluginV1Path, v1Sha, diag, sizeof(diag)) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, strlen(v1Sha) == 64u);

    NovaDynamicLibrary lib{};
    ValidatorState val{};

    /* 3. NOVA_DYNAMIC_FLAG_REQUIRE_SHA256 without expected_sha256 fails closed */
    NovaDynamicPluginSpec reqNoSha{};
    reqNoSha.struct_size = static_cast<uint32_t>(sizeof(reqNoSha));
    reqNoSha.library_path = kPluginV1Path;
    reqNoSha.flags = NOVA_DYNAMIC_FLAG_REQUIRE_SHA256;
    reqNoSha.validate_pre_load = TestPreLoadValidator;
    reqNoSha.validator_user_data = &val;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&reqNoSha, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);
    DYN_CHECK(ctx, val.calls == 0u);

    /* 4. Malformed & all-zero SHA-256 digests fail closed */
    const char* badHexes[] = {
        "short",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "g000000000000000000000000000000000000000000000000000000000000001",
    };
    for (size_t i = 0u; i < sizeof(badHexes) / sizeof(badHexes[0]); ++i) {
        NovaDynamicPluginSpec badHexSpec{};
        badHexSpec.struct_size = static_cast<uint32_t>(sizeof(badHexSpec));
        badHexSpec.library_path = kPluginV1Path;
        badHexSpec.expected_sha256 = badHexes[i];
        badHexSpec.validate_pre_load = TestPreLoadValidator;
        badHexSpec.validator_user_data = &val;
        DYN_CHECK(ctx, NovaDynamicPlugin_Open(&badHexSpec, &lib, diag, sizeof(diag)) ==
                           NOVA_EXT_ERR_VALIDATION_FAILED);
    }
    DYN_CHECK(ctx, val.calls == 0u);

    /* 5. Real SHA-256 mismatch rejects BEFORE validate_pre_load and BEFORE LoadLibrary/dlopen */
    char flippedSha[65]{};
    memcpy(flippedSha, v1Sha, 65u);
    flippedSha[0] = (flippedSha[0] == 'a') ? 'b' : 'a';
    NovaDynamicPluginSpec mismatchSpec{};
    mismatchSpec.struct_size = static_cast<uint32_t>(sizeof(mismatchSpec));
    mismatchSpec.library_path = kPluginV1Path;
    mismatchSpec.expected_sha256 = flippedSha;
    mismatchSpec.flags = NOVA_DYNAMIC_FLAG_REQUIRE_SHA256;
    mismatchSpec.validate_pre_load = TestPreLoadValidator;
    mismatchSpec.validator_user_data = &val;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&mismatchSpec, &lib, diag, sizeof(diag)) ==
                       NOVA_EXT_ERR_VALIDATION_FAILED);
    DYN_CHECK(ctx, strstr(diag, "SHA-256") != nullptr);
    DYN_CHECK(ctx, val.calls == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
#endif

    /* 6. Valid SHA-256 (uppercase hex accepted too) passes and loads cleanly */
    char upperSha[65]{};
    for (size_t i = 0u; i < 64u; ++i) {
        char c = v1Sha[i];
        upperSha[i] = (c >= 'a' && c <= 'f') ? static_cast<char>(c - 'a' + 'A') : c;
    }
    upperSha[64] = '\0';
    NovaDynamicPluginSpec okShaSpec{};
    okShaSpec.struct_size = static_cast<uint32_t>(sizeof(okShaSpec));
    okShaSpec.library_path = kPluginV1Path;
    okShaSpec.expected_sha256 = upperSha;
    okShaSpec.flags = NOVA_DYNAMIC_FLAG_REQUIRE_SHA256;
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&okShaSpec, &lib, diag, sizeof(diag)) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_Close(&lib) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
}

void TestLoadIntoHostNegotiatedPartialInitDuplicateAndUtf8(TestContext& ctx) {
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
    badSymSpec.plugin_id = "host.missing.sym";
    NovaDynamicLibrary lib{};
    NovaNegotiationResult neg{};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &contract, &badSymSpec, &lib, &neg) ==
                       NOVA_EXT_ERR_MISSING_SYMBOL);
    DYN_CHECK(ctx, neg.status == NOVA_EXT_ERR_MISSING_SYMBOL);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("host.missing.sym", 0u) == 0u);

    /* 2. Incompatible ABI major, ABI minor range & missing capability fail BEFORE Open/validator */
    ValidatorState val{};
    NovaDynamicPluginSpec gatedGoodSpec{};
    gatedGoodSpec.struct_size = static_cast<uint32_t>(sizeof(gatedGoodSpec));
    gatedGoodSpec.library_path = kPluginV1Path;
    gatedGoodSpec.validate_pre_load = TestPreLoadValidator;
    gatedGoodSpec.validator_user_data = &val;

    NovaPluginContract badAbiContract = contract;
    badAbiContract.min_host_abi = {2u, 0u};
    badAbiContract.max_host_abi = {2u, 0u};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &badAbiContract, &gatedGoodSpec, &lib,
                                                  &neg) == NOVA_EXT_ERR_ABI_MAJOR_MISMATCH);
    DYN_CHECK(ctx, val.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u);

    NovaPluginContract badRangeContract = contract;
    badRangeContract.min_host_abi = {1u, 2u};
    badRangeContract.max_host_abi = {1u, 3u};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &badRangeContract, &gatedGoodSpec, &lib,
                                                  &neg) == NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);
    DYN_CHECK(ctx, val.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u);

    NovaPluginContract missingCapContract = contract;
    missingCapContract.required_capabilities |= NOVA_HOST_CAP_TELEMETRY;
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &missingCapContract, &gatedGoodSpec,
                                                  &lib, &neg) == NOVA_EXT_ERR_CAPABILITY_MISSING);
    DYN_CHECK(ctx, (neg.missing_capabilities & NOVA_HOST_CAP_TELEMETRY) != 0u);
    DYN_CHECK(ctx, val.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u);

    /* 3. Entry initialization failure closes OS handle, releases plugin_id, leaves host clean */
    NovaDynamicPluginSpec failEntrySpec{};
    failEntrySpec.struct_size = static_cast<uint32_t>(sizeof(failEntrySpec));
    failEntrySpec.library_path = kPluginV2Path;
    failEntrySpec.entry_symbol = "nova_plugin_failing_entry";
    failEntrySpec.plugin_id = "host.failing.init";
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &contract, &failEntrySpec, &lib, &neg) ==
                       NOVA_EXT_ERR_INVALID_STATE);
    DYN_CHECK(ctx, neg.status == NOVA_EXT_ERR_INVALID_STATE);
    DYN_CHECK(ctx, neg.diagnostic[0] != '\0');
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("host.failing.init", 0u) == 0u);
    DYN_CHECK(ctx, host->registered_count == 0u && NovaExtensionHost_ActiveAllocCount(host) == 0u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* 4. Valid negotiated load with plugin_id + duplicate plugin_id rejection */
    NovaDynamicPluginSpec goodSpec{};
    goodSpec.struct_size = static_cast<uint32_t>(sizeof(goodSpec));
    goodSpec.library_path = kPluginV1Path;
    goodSpec.plugin_id = "host.dyn.alpha";
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoHost(host, &info, &profile, &contract, &goodSpec, &lib, &neg) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("host.dyn.alpha", 0u) == 1u);
    DYN_CHECK(ctx, neg.negotiated_abi.major == 1u && neg.negotiated_abi.minor == 1u);
    DYN_CHECK(ctx, neg.negotiated_optional_features == NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);

    /* Duplicate load of the same plugin_id into another library handle is rejected BEFORE OS load */
    NovaDynamicLibrary dupLib{};
    NovaDynamicPluginSpec dupSpec{};
    dupSpec.struct_size = static_cast<uint32_t>(sizeof(dupSpec));
    dupSpec.library_path = kPluginV2Path;
    dupSpec.plugin_id = "host.dyn.alpha";
    dupSpec.validate_pre_load = TestPreLoadValidator;
    dupSpec.validator_user_data = &val;
    char dupDiag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_Open(&dupSpec, &dupLib, dupDiag, sizeof(dupDiag)) ==
                       NOVA_EXT_ERR_ALREADY_EXISTS);
    DYN_CHECK(ctx, val.calls == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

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
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("host.dyn.alpha", 0u) == 0u);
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

void TestLiveDllHotUpgradeDowngradeAndRollback(TestContext& ctx) {
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);

    char v1Sha[65]{};
    char v2Sha[65]{};
    char shaDiag[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    DYN_CHECK(ctx, NovaDynamicPlugin_ComputeFileSha256(kPluginV1Path, v1Sha, shaDiag, sizeof(shaDiag)) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ComputeFileSha256(kPluginV2Path, v2Sha, shaDiag, sizeof(shaDiag)) ==
                       NOVA_EXT_OK);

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

    NovaExtensionState initState{};
    initState.language = "dyn-plugin";
    initState.language_length = 10u;
    initState.bytes = nullptr;
    initState.size = 0u;

    /* 0a. Partial init failure in LoadIntoSlot (v2 allocates 64B scratch + creates instance + fails restore)
     * MUST clean up all allocations, call FreeLibrary/dlclose, release plugin_id, and leave slot reusable. */
    {
        const uint8_t dummySnap[4] = {1u, 2u, 3u, 4u};
        NovaExtensionState failInitState{};
        failInitState.language = "dyn-plugin";
        failInitState.language_length = 10u;
        failInitState.bytes = dummySnap;
        failInitState.size = sizeof(dummySnap);

        NovaDynamicPluginSpec partialFailSpec{};
        partialFailSpec.struct_size = static_cast<uint32_t>(sizeof(partialFailSpec));
        partialFailSpec.library_path = kPluginV2Path;
        partialFailSpec.entry_symbol = "nova_plugin_failing_restore_entry";
        partialFailSpec.plugin_id = "gameplay.partial.fail";

        NovaNegotiationResult failNeg{};
        DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &kHostIdentity11, &contract,
                                                      &partialFailSpec, &kPluginIdentity11, &failInitState,
                                                      1u, 1u, &failNeg) == NOVA_EXT_ERR_INVALID_ENCODING);
        DYN_CHECK(ctx, failNeg.status == NOVA_EXT_ERR_INVALID_ENCODING);
        DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
        DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.partial.fail", 0u) == 0u);
        DYN_CHECK(ctx, slot.active == nullptr && slot.candidate == nullptr && slot.retired == nullptr);
#if defined(_WIN32)
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }

    /* 0b. Identity mismatch in LoadIntoSlot fails BEFORE Open/validator */
    {
        ValidatorState val{};
        NovaDynamicPluginSpec badIdSpec{};
        badIdSpec.struct_size = static_cast<uint32_t>(sizeof(badIdSpec));
        badIdSpec.library_path = kPluginV1Path;
        badIdSpec.validate_pre_load = TestPreLoadValidator;
        badIdSpec.validator_user_data = &val;
        NovaNegotiationResult idNeg{};
        DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &kHostIdentity11, &contract,
                                                      &badIdSpec, &kPluginIdentityBadSha, &initState, 1u,
                                                      1u, &idNeg) == NOVA_EXT_ERR_ABI_MISMATCH);
        DYN_CHECK(ctx, val.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 0u);
    }

    /* 1. Load real v1 DLL into NovaExtensionSlot with plugin_id, version 1.1, and SHA-256 verification */
    NovaDynamicPluginSpec v1Spec{};
    v1Spec.struct_size = static_cast<uint32_t>(sizeof(v1Spec));
    v1Spec.library_path = kPluginV1Path;
    v1Spec.expected_sha256 = v1Sha;
    v1Spec.flags = NOVA_DYNAMIC_FLAG_REQUIRE_SHA256;
    v1Spec.plugin_id = "gameplay.core";
    v1Spec.plugin_version = {1u, 1u};

    NovaNegotiationResult loadNeg{};
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &kHostIdentity11, &contract, &v1Spec,
                                                  &kPluginIdentity10, &initState, 1u, 1u, &loadNeg) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.core", 0u) == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* 1b. Calling LoadIntoSlot on an already-occupied slot MUST fail closed (no leaked retired handle) */
    {
        ValidatorState val{};
        NovaDynamicPluginSpec occupiedSpec{};
        occupiedSpec.struct_size = static_cast<uint32_t>(sizeof(occupiedSpec));
        occupiedSpec.library_path = kPluginV2Path;
        occupiedSpec.validate_pre_load = TestPreLoadValidator;
        occupiedSpec.validator_user_data = &val;
        NovaNegotiationResult occNeg{};
        DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &kHostIdentity11, &contract,
                                                      &occupiedSpec, &kPluginIdentity11, &initState, 1u,
                                                      2u, &occNeg) == NOVA_EXT_ERR_INVALID_STATE);
        DYN_CHECK(ctx, val.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 1u);
    }

    /* 1c. Duplicate load of same plugin_id into a second slot fails closed BEFORE OS load */
    {
        NovaExtensionSlot slot2{};
        ValidatorState val{};
        NovaDynamicPluginSpec dupSlotSpec{};
        dupSlotSpec.struct_size = static_cast<uint32_t>(sizeof(dupSlotSpec));
        dupSlotSpec.library_path = kPluginV2Path;
        dupSlotSpec.plugin_id = "gameplay.core";
        dupSlotSpec.validate_pre_load = TestPreLoadValidator;
        dupSlotSpec.validator_user_data = &val;
        NovaNegotiationResult dupNeg{};
        DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot2, &profile, &kHostIdentity11, &contract,
                                                      &dupSlotSpec, &kPluginIdentity11, &initState, 1u,
                                                      2u, &dupNeg) == NOVA_EXT_ERR_ALREADY_EXISTS);
        DYN_CHECK(ctx, val.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 1u);
        DYN_CHECK(ctx, slot2.active == nullptr);
#if defined(_WIN32)
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }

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

    /* 2. Upgrade blocked while lease is active -> v2 DLL never even opened, v1 stays live */
    NovaDynamicPluginSpec v2Spec{};
    v2Spec.struct_size = static_cast<uint32_t>(sizeof(v2Spec));
    v2Spec.library_path = kPluginV2Path;
    v2Spec.expected_sha256 = v2Sha;
    v2Spec.flags = NOVA_DYNAMIC_FLAG_REQUIRE_SHA256;
    v2Spec.plugin_id = "gameplay.core";
    v2Spec.plugin_version = {2u, 0u};

    {
        ValidatorState busyVal{};
        NovaDynamicPluginSpec busySpec = v2Spec;
        busySpec.validate_pre_load = TestPreLoadValidator;
        busySpec.validator_user_data = &busyVal;
        NovaUpgradeResult busyResult{};
        DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract, &busySpec,
                                                       &kPluginIdentity11, 2u, nullptr, nullptr, nullptr,
                                                       &busyResult) == NOVA_EXT_ERR_INVALID_STATE);
        DYN_CHECK(ctx, busyResult.rolled_back == 1u);
        DYN_CHECK(ctx, busyVal.calls == 0u);
        DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
        DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }
    DYN_CHECK(ctx, NovaExtension_Return(&lease) == NOVA_EXT_OK);

    /* 2b. Semantic version downgrade (active 1.1 -> candidate 1.0) rejected BEFORE OS load */
    {
        ValidatorState downVal{};
        NovaDynamicPluginSpec downSpec = v2Spec;
        downSpec.plugin_version = {1u, 0u};
        downSpec.validate_pre_load = TestPreLoadValidator;
        downSpec.validator_user_data = &downVal;
        NovaUpgradeResult downRes{};
        DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract, &downSpec,
                                                       &kPluginIdentity10, 2u, nullptr, nullptr, nullptr,
                                                       &downRes) == NOVA_EXT_ERR_VERSION_DOWNGRADE);
        DYN_CHECK(ctx, downRes.rolled_back == 1u && downRes.final_phase == NOVA_UPGRADE_PHASE_ROLLED_BACK);
        DYN_CHECK(ctx, strstr(downRes.diagnostic, "downgrade") != nullptr);
        DYN_CHECK(ctx, downVal.calls == 0u && NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
        DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }

    /* 2c. Bad SHA-256 mismatch on candidate v2 rejected BEFORE OS load */
    {
        char badV2Sha[65]{};
        memcpy(badV2Sha, v2Sha, 65u);
        badV2Sha[63] = (badV2Sha[63] == '0') ? '1' : '0';
        NovaDynamicPluginSpec badShaSpec = v2Spec;
        badShaSpec.expected_sha256 = badV2Sha;
        NovaUpgradeResult badShaRes{};
        DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract,
                                                       &badShaSpec, &kPluginIdentity11, 2u, nullptr,
                                                       nullptr, nullptr, &badShaRes) ==
                           NOVA_EXT_ERR_VALIDATION_FAILED);
        DYN_CHECK(ctx, badShaRes.rolled_back == 1u && NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
        DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }

    /* 2d. Export state failure during upgrade rolls back and closes v2 handle immediately */
    {
        NovaUpgradeResult expFailRes{};
        DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract, &v2Spec,
                                                       &kPluginIdentity11, 2u, FailingExportCallback, nullptr,
                                                       nullptr, &expFailRes) ==
                           NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED);
        DYN_CHECK(ctx, expFailRes.rolled_back == 1u && NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
        DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV1Path));
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }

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
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.core", 0u) == 1u);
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

    /* Verify v1 DLL is completely intact after all rollbacks and can still accept mutations */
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
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.core", 0u) == 1u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* 5b. Identity minor downgrade (active v2 identity 1.1 -> v1 identity 1.0) rejected BEFORE OS load */
    {
        ValidatorState downVal{};
        NovaDynamicPluginSpec downToV1 = v1Spec;
        downToV1.plugin_version = {0u, 0u}; /* prove identity downgrade alone is caught */
        downToV1.validate_pre_load = TestPreLoadValidator;
        downToV1.validator_user_data = &downVal;
        NovaUpgradeResult downRes{};
        DYN_CHECK(ctx, NovaDynamicPlugin_UpgradeInHost(&slot, &profile, &kHostIdentity11, &contract, &downToV1,
                                                       &kPluginIdentity10, 6u, nullptr, nullptr, nullptr,
                                                       &downRes) == NOVA_EXT_ERR_VERSION_DOWNGRADE);
        DYN_CHECK(ctx, downRes.rolled_back == 1u && downVal.calls == 0u);
        DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
#if defined(_WIN32)
        DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
        DYN_CHECK(ctx, IsWindowsModuleLoaded(kPluginV2Path));
#endif
    }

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

    /* 6. Clean unload closes v2 DLL handle & releases plugin_id with zero OS handle leaks */
    DYN_CHECK(ctx, NovaExtension_Unload(&slot) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.core", 0u) == 0u);
#if defined(_WIN32)
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV1Path));
    DYN_CHECK(ctx, !IsWindowsModuleLoaded(kPluginV2Path));
#endif

    /* 7. After unload, the same plugin_id can be cleanly reloaded and unloaded again */
    DYN_CHECK(ctx, NovaDynamicPlugin_LoadIntoSlot(&slot, &profile, &kHostIdentity11, &contract, &v1Spec,
                                                  &kPluginIdentity10, &initState, 1u, 10u, &loadNeg) ==
                       NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 1u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.core", 0u) == 1u);
    DYN_CHECK(ctx, NovaExtension_Unload(&slot) == NOVA_EXT_OK);
    DYN_CHECK(ctx, NovaDynamicPlugin_ActiveHandleCount() == 0u);
    DYN_CHECK(ctx, NovaDynamicPlugin_IsPluginIdLoaded("gameplay.core", 0u) == 0u);
}

#endif

} // namespace

int main() {
    TestContext ctx;
    printf("NOVA_DYNAMIC_PLUGIN_LOADER_TESTS start\n");
#if defined(__EMSCRIPTEN__) || defined(__wasm__) || defined(NOVA_EXT_FORCE_STATIC_PLUGINS)
    RunCase(ctx, "DYN-WASM-01 fail-closed NOVA_EXT_ERR_UNSUPPORTED and path checks on static/WASM",
            TestUnsupportedPlatformFailClosed);
#else
    RunCase(ctx, "DYN-01 missing/empty/truncated file, UTF-8, symbol, validator and close",
            TestNegativeOpenSymbolAndValidator);
    RunCase(ctx, "DYN-02 path traversal, UNC/device, ADS, control chars and relative/base_dir confinement",
            TestPathSecurityTraversalUncAndRelativeConfinement);
    RunCase(ctx, "DYN-03 FIPS 180-4 SHA-256 verification and bad digest pre-load rejection",
            TestSha256IntegrityBoundary);
    RunCase(ctx, "DYN-04 LoadIntoHost ABI negotiation, partial init cleanup, duplicate plugin_id and UTF-8",
            TestLoadIntoHostNegotiatedPartialInitDuplicateAndUtf8);
    RunCase(ctx, "DYN-05 live v1->v2 upgrade, downgrade block, rollback and zero-leak unload",
            TestLiveDllHotUpgradeDowngradeAndRollback);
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
