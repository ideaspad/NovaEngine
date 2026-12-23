#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#include <emscripten/stack.h>
#endif

#include "mock_c99_lang.h"
#include "nova_extension_reload.h"

#define NOVA_EXT_CHECK(context, ...) \
    (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

#include "test_c21_negotiation_upgrade.hpp"

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_EXT_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_EXT_NOINLINE __declspec(noinline)
#else
#define NOVA_EXT_NOINLINE
#endif

namespace {

struct HostBox {
    NovaExtensionHost* ptr = nullptr;
    HostBox() noexcept {
        ptr = static_cast<NovaExtensionHost*>(calloc(1u, sizeof(NovaExtensionHost)));
        if (ptr != nullptr) {
            NovaExtensionHost_Init(ptr);
        }
    }
    ~HostBox() noexcept { free(ptr); }
    HostBox(const HostBox&) = delete;
    HostBox& operator=(const HostBox&) = delete;
    NovaExtensionHost& Ref() noexcept { return *ptr; }
};

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
    }

    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            printf("FAIL %s: %s (%s:%d)\n", currentCase, expression, file, line);
        }
    }

    void EndCase() noexcept {
        ++cases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL", currentCase,
               static_cast<unsigned long long>(caseChecks));
    }
};

void RunCase(TestContext& context, const char* name, void (*function)(TestContext&)) {
    context.BeginCase(name);
    function(context);
    context.EndCase();
}

bool ContainsText(const char* haystack, const char* needle) {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

NovaProcFn ResolverWithoutDebug(const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (strcmp(name, "nova_debug_trace_v1") == 0) {
        return nullptr;
    }
    return nova_extension_host_get_proc(name);
}

NovaProcFn ResolverWithoutRegister(const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (strcmp(name, "nova_language_register_v1") == 0) {
        return nullptr;
    }
    return nova_extension_host_get_proc(name);
}

NovaProcFn ResolverWithoutReport(const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (strcmp(name, "nova_report_error_v1") == 0) {
        return nullptr;
    }
    return nova_extension_host_get_proc(name);
}

uint32_t TextLength(const char* text) { return static_cast<uint32_t>(strlen(text)); }

int32_t CallLanguage(const NovaLanguageTableV1* table, void* instance, const char* method, const NovaValue* args,
                     uint32_t argCount, NovaValue* outResult) {
    return table->call(instance, table->user_data, method, TextLength(method), args, argCount, outResult);
}

int32_t GetProperty(const NovaLanguageTableV1* table, void* instance, const char* property, NovaValue* outValue) {
    return table->get(instance, table->user_data, property, TextLength(property), outValue);
}

int32_t SetProperty(const NovaLanguageTableV1* table, void* instance, const char* property, const NovaValue* value) {
    return table->set(instance, table->user_data, property, TextLength(property), value);
}

int32_t SnapshotLanguage(const NovaLanguageTableV1* table, void* instance, uint8_t* bytes, uint32_t capacity,
                         uint32_t* outWritten) {
    return table->snapshot(instance, table->user_data, bytes, capacity, outWritten);
}

int32_t RestoreLanguage(const NovaLanguageTableV1* table, void* instance, const uint8_t* bytes, uint32_t count) {
    return table->restore(instance, table->user_data, bytes, count);
}

NovaValue IntValue(int64_t value) {
    NovaValue result;
    memset(&result, 0, sizeof(result));
    result.kind = NOVA_VALUE_KIND_INT64;
    result.int_value = value;
    return result;
}

NovaValue StringValue(const char* data, uint32_t length) {
    NovaValue result;
    memset(&result, 0, sizeof(result));
    result.kind = NOVA_VALUE_KIND_STRING;
    result.string_data = data;
    result.string_length = length;
    return result;
}

int32_t LoadMock(NovaExtensionHost* host, NovaExtensionToken* token, NovaExtensionInitInfo* info,
                 NovaGetProcAddressFn resolver = nullptr) {
    NovaExtensionHost_FillInitInfo(host, token, info);
    if (resolver != nullptr) {
        info->get_proc_address = resolver;
    }
    return NovaExtensionHost_InvokeEntry(host, info, &nova_mock_extension_entry);
}

NOVA_EXT_NOINLINE void Abi01InitInfoNegotiationAndTokens(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaExtensionToken token;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &token) == &token);
    NovaExtensionInitInfo info;
    NovaExtensionHost_FillInitInfo(&host, &token, &info);
    NOVA_EXT_CHECK(context, info.struct_size == sizeof(NovaExtensionInitInfo));
    NOVA_EXT_CHECK(context, info.abi_major == NOVA_EXT_ABI_MAJOR && info.abi_minor == NOVA_EXT_ABI_MINOR);
    NOVA_EXT_CHECK(context, info.get_proc_address == &nova_extension_host_get_proc);
    NOVA_EXT_CHECK(context, info.library_token == &token);
    NOVA_EXT_CHECK(context, NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo));
    NOVA_EXT_CHECK(context, NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE <= sizeof(NovaLanguageTableV1));
    NOVA_EXT_CHECK(context, LoadMock(&host, &token, &info) == NOVA_EXT_OK);
    const NovaLanguageTableV1* table = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    NOVA_EXT_CHECK(context, table != nullptr);
    NOVA_EXT_CHECK(context, host.registered_count == 1u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_TraceCount(&host) >= 1u);
    if (table != nullptr) {
        NOVA_EXT_CHECK(context, table->struct_size >= NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE);
        NOVA_EXT_CHECK(context, table->abi_major == NOVA_EXT_ABI_MAJOR && table->abi_minor == NOVA_EXT_ABI_MINOR);
        NOVA_EXT_CHECK(context, table->language_name_len == 8u &&
                                       memcmp(table->language_name, "c99-mock", 8u) == 0);
        NOVA_EXT_CHECK(context, table->extension_len == 4u &&
                                       memcmp(table->extension, "mock", 4u) == 0);
        NOVA_EXT_CHECK(context, table->create != nullptr && table->destroy != nullptr &&
                                       table->call != nullptr && table->get != nullptr && table->set != nullptr &&
                                       table->snapshot != nullptr && table->restore != nullptr);
        NOVA_EXT_CHECK(context, (table->capabilities & NOVA_LANG_CAP_DEBUG_TRACE) != 0u);
    }

    {
        HostBox shortHostBox;
        NovaExtensionHost& shortHost = shortHostBox.Ref();
        NovaExtensionToken shortToken;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&shortHost, &shortToken) == &shortToken);
        NovaExtensionInitInfo full;
        NovaExtensionHost_FillInitInfo(&shortHost, &shortToken, &full);
        alignas(NovaExtensionInitInfo) unsigned char prefixBuffer[sizeof(NovaExtensionInitInfo)] = {};
        memcpy(prefixBuffer, &full, static_cast<size_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE));
        reinterpret_cast<NovaExtensionInitInfo*>(prefixBuffer)->struct_size =
                static_cast<uint32_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(
                                        &shortHost, reinterpret_cast<NovaExtensionInitInfo*>(prefixBuffer),
                                        &nova_mock_extension_entry) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, shortHost.registered_count == 1u);
        NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&shortHost, NOVA_MOCK_LANGUAGE_NAME, 8u) != nullptr);
    }
    {
        HostBox shortStructHostBox;
        NovaExtensionHost& shortStructHost = shortStructHostBox.Ref();
        NovaExtensionToken shortStructToken;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&shortStructHost, &shortStructToken) == &shortStructToken);
        NovaExtensionInitInfo infoShort;
        NovaExtensionHost_FillInitInfo(&shortStructHost, &shortStructToken, &infoShort);
        infoShort.struct_size = static_cast<uint32_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE - 4u);
        NOVA_EXT_CHECK(context, nova_mock_extension_entry(&infoShort) == NOVA_EXT_ERR_SHORT_STRUCT);
        NOVA_EXT_CHECK(context, shortStructHost.registered_count == 0u);
        NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&shortStructHost, &infoShort,
                                                              &nova_mock_extension_entry) ==
                                       NOVA_EXT_ERR_SHORT_STRUCT);
        NOVA_EXT_CHECK(context, shortStructHost.registered_count == 0u &&
                                       NovaExtensionHost_FindLanguage(&shortStructHost, "c99-mock", 8u) == nullptr);
    }
    {
        HostBox majorHostBox;
        NovaExtensionHost& majorHost = majorHostBox.Ref();
        NovaExtensionToken majorToken;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&majorHost, &majorToken) == &majorToken);
        NovaExtensionInitInfo infoMajor;
        NovaExtensionHost_FillInitInfo(&majorHost, &majorToken, &infoMajor);
        infoMajor.abi_major = 2u;
        NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&majorHost, &infoMajor, &nova_mock_extension_entry) ==
                                       NOVA_EXT_ERR_ABI_MISMATCH);
        NOVA_EXT_CHECK(context, majorHost.registered_count == 0u &&
                                       NovaExtensionHost_FindLanguage(&majorHost, "c99-mock", 8u) == nullptr);
        NOVA_EXT_CHECK(context, NovaExtensionHost_Diagnostic(&majorHost)[0] != '\0');
    }
    {
        HostBox tableHostBox;
        NovaExtensionHost& tableHost = tableHostBox.Ref();
        NovaExtensionToken tableToken;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&tableHost, &tableToken) == &tableToken);
        NovaExtensionInitInfo tableInfo;
        NOVA_EXT_CHECK(context, LoadMock(&tableHost, &tableToken, &tableInfo) == NOVA_EXT_OK);
        const NovaLanguageTableV1* original =
                NovaExtensionHost_FindLanguage(&tableHost, NOVA_MOCK_LANGUAGE_NAME, 8u);
        NOVA_EXT_CHECK(context, original != nullptr);
        NovaLanguageRegisterFn registerFn = reinterpret_cast<NovaLanguageRegisterFn>(
                nova_extension_host_get_proc("nova_language_register_v1"));
        NOVA_EXT_CHECK(context, registerFn != nullptr);
        if (original != nullptr && registerFn != nullptr) {
            NovaLanguageTableV1 badMinor = *original;
            badMinor.abi_minor = 1u;
            NOVA_EXT_CHECK(context, registerFn(&tableToken, &badMinor) == NOVA_EXT_ERR_ABI_MISMATCH);
            NovaLanguageTableV1 badMajor = *original;
            badMajor.abi_major = 2u;
            NOVA_EXT_CHECK(context, registerFn(&tableToken, &badMajor) == NOVA_EXT_ERR_ABI_MISMATCH);
            NOVA_EXT_CHECK(context, tableHost.registered_count == 1u &&
                                           NovaExtensionHost_FindLanguage(&tableHost, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                                   original);
        }

        NovaExtensionHost_RevokeToken(&tableHost, &tableToken);
        if (original != nullptr && registerFn != nullptr) {
            NOVA_EXT_CHECK(context, registerFn(&tableToken, original) == NOVA_EXT_ERR_INVALID_TOKEN);
        }
        NovaExtensionInitInfo staleInfo;
        NovaExtensionHost_FillInitInfo(&tableHost, &tableToken, &staleInfo);
        NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&tableHost, &staleInfo, &nova_mock_extension_entry) ==
                                       NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_EXT_CHECK(context, tableHost.registered_count == 1u &&
                                       NovaExtensionHost_FindLanguage(&tableHost, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                               original);
        NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveToken(&tableHost) == nullptr);
    }
}

NOVA_EXT_NOINLINE void Abi02ProcQueryAndMissingSymbolDiagnostics(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaProcFn proc = nullptr;
    NOVA_EXT_CHECK(context, NovaExtensionHost_QueryProc(&host, "nova_language_register_v1", &proc) == NOVA_EXT_OK &&
                                   proc != nullptr);
    proc = nullptr;
    NOVA_EXT_CHECK(context, NovaExtensionHost_QueryProc(&host, "does_not_exist_v1", &proc) ==
                                   NOVA_EXT_ERR_MISSING_SYMBOL);
    NOVA_EXT_CHECK(context, proc == nullptr);
    NOVA_EXT_CHECK(context, ContainsText(NovaExtensionHost_Diagnostic(&host),
                                         "missing host symbol: does_not_exist_v1"));
    NOVA_EXT_CHECK(context, host.last_status == NOVA_EXT_ERR_MISSING_SYMBOL);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("unknown_symbol") == nullptr);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc(nullptr) == nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_QueryProc(&host, nullptr, &proc) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, NovaExtensionHost_QueryProc(&host, "nova_alloc_v1", nullptr) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("nova_alloc_v1") != nullptr);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("nova_free_v1") != nullptr);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("nova_value_clone_v1") != nullptr);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("nova_value_release_v1") != nullptr);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("nova_report_error_v1") != nullptr);
    NOVA_EXT_CHECK(context, nova_extension_host_get_proc("nova_debug_trace_v1") != nullptr);

    {
        HostBox optionalHostBox;
        NovaExtensionHost& optionalHost = optionalHostBox.Ref();
        NovaExtensionToken token;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&optionalHost, &token) == &token);
        NovaExtensionInitInfo info;
        NOVA_EXT_CHECK(context, LoadMock(&optionalHost, &token, &info, &ResolverWithoutDebug) == NOVA_EXT_OK);
        const NovaLanguageTableV1* table =
                NovaExtensionHost_FindLanguage(&optionalHost, NOVA_MOCK_LANGUAGE_NAME, 8u);
        NOVA_EXT_CHECK(context, table != nullptr && optionalHost.registered_count == 1u);
        if (table != nullptr) {
            NOVA_EXT_CHECK(context, (table->capabilities & NOVA_LANG_CAP_DEBUG_TRACE) == 0u);
            const uint32_t expected = NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_STATIC_TYPING |
                                      NOVA_LANG_CAP_STATE_MIGRATION;
            NOVA_EXT_CHECK(context, table->capabilities == expected);
        }
        NOVA_EXT_CHECK(context, NovaExtensionHost_TraceCount(&optionalHost) == 0u);
    }
    {
        HostBox missingHostBox;
        NovaExtensionHost& missingHost = missingHostBox.Ref();
        NovaExtensionToken token;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&missingHost, &token) == &token);
        NovaExtensionInitInfo info;
        NOVA_EXT_CHECK(context, LoadMock(&missingHost, &token, &info, &ResolverWithoutRegister) ==
                                       NOVA_EXT_ERR_MISSING_SYMBOL);
        NOVA_EXT_CHECK(context, missingHost.registered_count == 0u &&
                                       NovaExtensionHost_FindLanguage(&missingHost, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                               nullptr);
        NOVA_EXT_CHECK(context, ContainsText(NovaExtensionHost_Diagnostic(&missingHost),
                                             "missing host proc: nova_language_register_v1"));
        NOVA_EXT_CHECK(context, missingHost.last_status == NOVA_EXT_ERR_MISSING_SYMBOL);
    }
    {
        HostBox noReportHostBox;
        NovaExtensionHost& noReportHost = noReportHostBox.Ref();
        NovaExtensionToken token;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&noReportHost, &token) == &token);
        NovaExtensionInitInfo info;
        NOVA_EXT_CHECK(context, LoadMock(&noReportHost, &token, &info, &ResolverWithoutReport) ==
                                       NOVA_EXT_ERR_MISSING_SYMBOL);
        NOVA_EXT_CHECK(context, noReportHost.registered_count == 0u);
        NOVA_EXT_CHECK(context, NovaExtensionHost_Diagnostic(&noReportHost)[0] != '\0');
    }
}

NOVA_EXT_NOINLINE void Abi03AllocFreeDomainProtocol(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaExtensionToken token;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &token) == &token);
    NovaAllocFn allocFn = reinterpret_cast<NovaAllocFn>(nova_extension_host_get_proc("nova_alloc_v1"));
    NovaFreeFn freeFn = reinterpret_cast<NovaFreeFn>(nova_extension_host_get_proc("nova_free_v1"));
    NovaValueCloneFn cloneFn = reinterpret_cast<NovaValueCloneFn>(nova_extension_host_get_proc("nova_value_clone_v1"));
    NovaValueReleaseFn releaseFn =
            reinterpret_cast<NovaValueReleaseFn>(nova_extension_host_get_proc("nova_value_release_v1"));
    NovaReportErrorFn reportFn =
            reinterpret_cast<NovaReportErrorFn>(nova_extension_host_get_proc("nova_report_error_v1"));
    NOVA_EXT_CHECK(context, allocFn != nullptr && freeFn != nullptr && cloneFn != nullptr &&
                                   releaseFn != nullptr && reportFn != nullptr);
    if (allocFn == nullptr || freeFn == nullptr || cloneFn == nullptr || releaseFn == nullptr ||
        reportFn == nullptr) {
        return;
    }
    void* block = nullptr;
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, 64u, 64u, &block) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, block != nullptr && (reinterpret_cast<uintptr_t>(block) % 64u) == 0u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 1u &&
                                   NovaExtensionHost_ActiveAllocBytes(&host) == 64u);
    if (block != nullptr) {
        memset(block, 0xAB, 64u);
        NOVA_EXT_CHECK(context, freeFn(&token, 2u, block) == NOVA_EXT_ERR_CROSS_DOMAIN);
        NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 1u &&
                                       NovaExtensionHost_ActiveAllocBytes(&host) == 64u);
        NOVA_EXT_CHECK(context, static_cast<unsigned char*>(block)[0] == 0xABu);
        NOVA_EXT_CHECK(context, freeFn(&token, 1u, block) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                                       NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
        NOVA_EXT_CHECK(context, freeFn(&token, 1u, block) == NOVA_EXT_ERR_INVALID_ARGUMENT);
        NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u);
    }
    void* second = nullptr;
    NOVA_EXT_CHECK(context, allocFn(&token, 2u, 32u, 32u, &second) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, second != nullptr && (reinterpret_cast<uintptr_t>(second) % 32u) == 0u);
    NOVA_EXT_CHECK(context, freeFn(&token, 1u, second) == NOVA_EXT_ERR_CROSS_DOMAIN);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 1u);
    NOVA_EXT_CHECK(context, freeFn(&token, 2u, second) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u);

    void* ignored = nullptr;
    NOVA_EXT_CHECK(context, allocFn(&token, 0u, 16u, 8u, &ignored) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, 0u, 8u, &ignored) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, 16u, 3u, &ignored) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, 16u, 0u, &ignored) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, 16u, 8u, nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, (64u * 1024u * 1024u) + 1u, 8u, &ignored) ==
                                   NOVA_EXT_ERR_OUT_OF_MEMORY && ignored == nullptr);
    NOVA_EXT_CHECK(context, freeFn(&token, 1u, nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, freeFn(&token, 0u, second) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u);

    NovaValue source = StringValue("hello", 5u);
    NovaValue destination;
    memset(&destination, 0, sizeof(destination));
    NOVA_EXT_CHECK(context, cloneFn(&token, &destination, &source) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, destination.kind == NOVA_VALUE_KIND_STRING && destination.string_length == 5u &&
                                   destination.string_data == source.string_data);
    NOVA_EXT_CHECK(context, releaseFn(&token, &destination) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, destination.kind == NOVA_VALUE_KIND_NIL && destination.string_data == nullptr &&
                                   destination.string_length == 0u);
    NovaValue badKind;
    memset(&badKind, 0, sizeof(badKind));
    badKind.kind = 99u;
    NOVA_EXT_CHECK(context, cloneFn(&token, &destination, &badKind) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, cloneFn(&token, nullptr, &source) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, cloneFn(&token, &destination, nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, releaseFn(&token, nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);

    NOVA_EXT_CHECK(context, reportFn(&token, "boom", 4u, NOVA_EXT_ERR_INVALID_STATE) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, strcmp(NovaExtensionHost_Diagnostic(&host), "boom") == 0);
    NOVA_EXT_CHECK(context, host.last_status == NOVA_EXT_ERR_INVALID_STATE);
    char longMessage[NOVA_EXT_DIAGNOSTIC_CAPACITY + 64];
    memset(longMessage, 'x', sizeof(longMessage));
    NOVA_EXT_CHECK(context, reportFn(&token, longMessage, static_cast<uint32_t>(sizeof(longMessage)),
                                     NOVA_EXT_ERR_INVALID_STATE) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, strlen(NovaExtensionHost_Diagnostic(&host)) == NOVA_EXT_DIAGNOSTIC_CAPACITY - 1u);
    NOVA_EXT_CHECK(context, reportFn(&token, nullptr, 4u, NOVA_EXT_ERR_INVALID_STATE) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NovaExtensionHost_ClearDiagnostic(&host);
    NOVA_EXT_CHECK(context, NovaExtensionHost_Diagnostic(&host)[0] == '\0');

    NovaExtensionHost_RevokeToken(&host, &token);
    void* stalePtr = nullptr;
    NOVA_EXT_CHECK(context, allocFn(&token, 1u, 16u, 8u, &stalePtr) == NOVA_EXT_ERR_INVALID_TOKEN &&
                                   stalePtr == nullptr);
    NOVA_EXT_CHECK(context, freeFn(&token, 2u, second) == NOVA_EXT_ERR_INVALID_TOKEN);
    NOVA_EXT_CHECK(context, cloneFn(&token, &destination, &source) == NOVA_EXT_ERR_INVALID_TOKEN);
    NOVA_EXT_CHECK(context, releaseFn(&token, &destination) == NOVA_EXT_ERR_INVALID_TOKEN);
    NOVA_EXT_CHECK(context, reportFn(&token, "x", 1u, NOVA_EXT_ERR_INVALID_STATE) == NOVA_EXT_ERR_INVALID_TOKEN);
}

NOVA_EXT_NOINLINE void Abi04C99MockLanguageEndToEnd(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaExtensionToken token;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &token) == &token);
    NovaExtensionInitInfo info;
    NOVA_EXT_CHECK(context, LoadMock(&host, &token, &info) == NOVA_EXT_OK);
    const NovaLanguageTableV1* table = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    NOVA_EXT_CHECK(context, table != nullptr && host.registered_count == 1u);
    if (table == nullptr) {
        return;
    }
    NOVA_EXT_CHECK(context, (table->capabilities & NOVA_LANG_CAP_DEBUG_TRACE) != 0u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_TraceCount(&host) >= 1u);
    void* instance = table->create(table->user_data);
    NOVA_EXT_CHECK(context, instance != nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 1u &&
                                   NovaExtensionHost_ActiveAllocBytes(&host) > 0u);
    if (instance == nullptr) {
        return;
    }

    NovaValue result;
    NovaValue args[2] = {IntValue(10), IntValue(0)};
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", args, 1u, &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == 10);
    args[0] = IntValue(5);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", args, 1u, &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == 15);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == 15);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "counter", &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == 2);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "name", &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, result.kind == NOVA_VALUE_KIND_STRING && result.string_length == 8u &&
                                   memcmp(result.string_data, "c99-mock", 8u) == 0);

    NovaValue stringProperty = StringValue("hero", 4u);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "name", &stringProperty) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "name", &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, result.kind == NOVA_VALUE_KIND_STRING && result.string_length == 4u &&
                                   memcmp(result.string_data, "hero", 4u) == 0);
    /* Self-aliasing set("name", get("name")) must not trigger overlapping memcpy UB. */
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "name", &result) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "name", &result) == NOVA_EXT_OK &&
                                   result.string_length == 4u && memcmp(result.string_data, "hero", 4u) == 0);
    NovaValue scoreProperty = IntValue(40);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "score", &scoreProperty) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK &&
                                   result.int_value == 40);

    NovaValue wrongScore = StringValue("40", 2u);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "score", &wrongScore) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK &&
                                   result.int_value == 40);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "unknown_method", args, 1u, &result) ==
                                   NOVA_EXT_ERR_NOT_FOUND);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", args, 0u, &result) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NovaValue boolArg = StringValue("x", 1u);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", &boolArg, 1u, &result) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NovaValue validAdd = IntValue(50);
    NOVA_EXT_CHECK(context, table->call(instance, table->user_data, "add_score", 9u, &validAdd, 1u, nullptr) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK &&
                                   result.int_value == 40);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "missing", &result) == NOVA_EXT_ERR_NOT_FOUND);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "missing", &scoreProperty) == NOVA_EXT_ERR_NOT_FOUND);
    NOVA_EXT_CHECK(context, table->get(nullptr, table->user_data, "score", 5u, &result) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, table->call(instance, table->user_data, nullptr, 0u, &validAdd, 1u, &result) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    const char* tooLongText = "too-long-name-exceeding-thirty-two-bytes";
    NovaValue tooLongName = StringValue(tooLongText, TextLength(tooLongText));
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "name", &tooLongName) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "name", &result) == NOVA_EXT_OK &&
                                   result.string_length == 4u);

    uint32_t requiredSize = 0;
    NOVA_EXT_CHECK(context, SnapshotLanguage(table, instance, nullptr, 0u, &requiredSize) ==
                                   NOVA_EXT_ERR_BUFFER_TOO_SMALL);
    NOVA_EXT_CHECK(context, requiredSize > 28u && requiredSize < 128u);
    uint8_t tinyBuffer[8] = {};
    uint32_t written = 0;
    NOVA_EXT_CHECK(context, SnapshotLanguage(table, instance, tinyBuffer, sizeof(tinyBuffer), &written) ==
                                   NOVA_EXT_ERR_BUFFER_TOO_SMALL);
    NOVA_EXT_CHECK(context, written == requiredSize);
    uint8_t snapshot[128] = {};
    written = 0;
    NOVA_EXT_CHECK(context, SnapshotLanguage(table, instance, snapshot, sizeof(snapshot), &written) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, written == requiredSize);
    uint8_t secondSnapshot[128] = {};
    uint32_t secondWritten = 0;
    NOVA_EXT_CHECK(context, SnapshotLanguage(table, instance, secondSnapshot, sizeof(secondSnapshot),
                                             &secondWritten) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, secondWritten == requiredSize &&
                                   memcmp(snapshot, secondSnapshot, requiredSize) == 0);
    NOVA_EXT_CHECK(context, SnapshotLanguage(table, instance, snapshot, sizeof(snapshot), nullptr) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, SnapshotLanguage(table, instance, nullptr, 0u, nullptr) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);

    NovaValue addHundred = IntValue(100);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", &addHundred, 1u, &result) == NOVA_EXT_OK &&
                                   result.int_value == 140);
    NovaValue changedName = StringValue("changed", 7u);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "name", &changedName) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "counter", &result) == NOVA_EXT_OK &&
                                   result.int_value == 3);

    uint8_t corrupt[128] = {};
    memcpy(corrupt, snapshot, requiredSize);
    corrupt[0] ^= 0xFFu;
    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, corrupt, requiredSize) ==
                                   NOVA_EXT_ERR_INVALID_STATE);
    memcpy(corrupt, snapshot, requiredSize);
    corrupt[4] = 2u;
    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, corrupt, requiredSize) ==
                                   NOVA_EXT_ERR_INVALID_STATE);
    memcpy(corrupt, snapshot, requiredSize);
    corrupt[24] = 33u;
    corrupt[25] = 0u;
    corrupt[26] = 0u;
    corrupt[27] = 0u;
    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, corrupt, requiredSize) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, snapshot, requiredSize - 1u) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    /* Trailing garbage bytes past exact snapshot size must be rejected. */
    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, snapshot, requiredSize + 1u) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, nullptr, requiredSize) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK &&
                                   result.int_value == 140);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "counter", &result) == NOVA_EXT_OK &&
                                   result.int_value == 3);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "name", &result) == NOVA_EXT_OK &&
                                   result.string_length == 7u && memcmp(result.string_data, "changed", 7u) == 0);

    NOVA_EXT_CHECK(context, RestoreLanguage(table, instance, snapshot, requiredSize) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK &&
                                   result.int_value == 40);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "counter", &result) == NOVA_EXT_OK &&
                                   result.int_value == 2);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "name", &result) == NOVA_EXT_OK &&
                                   result.string_length == 4u && memcmp(result.string_data, "hero", 4u) == 0);

    NovaLanguageRegisterFn registerFn = reinterpret_cast<NovaLanguageRegisterFn>(
            nova_extension_host_get_proc("nova_language_register_v1"));
    NOVA_EXT_CHECK(context, registerFn != nullptr);
    if (registerFn != nullptr) {
        NovaLanguageTableV1 duplicate = *table;
        NOVA_EXT_CHECK(context, registerFn(&token, &duplicate) == NOVA_EXT_ERR_ALREADY_EXISTS);
        NovaLanguageTableV1 missingCallback = *table;
        missingCallback.restore = nullptr;
        NOVA_EXT_CHECK(context, registerFn(&token, &missingCallback) == NOVA_EXT_ERR_INVALID_ARGUMENT);
        NovaLanguageTableV1 shortTable = *table;
        shortTable.struct_size = static_cast<uint32_t>(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE - 4u);
        NOVA_EXT_CHECK(context, registerFn(&token, &shortTable) == NOVA_EXT_ERR_SHORT_STRUCT);
        NovaLanguageTableV1 wrongMajor = *table;
        wrongMajor.abi_major = 2u;
        NOVA_EXT_CHECK(context, registerFn(&token, &wrongMajor) == NOVA_EXT_ERR_ABI_MISMATCH);
        NovaLanguageTableV1 wrongMinor = *table;
        wrongMinor.abi_minor = 1u;
        NOVA_EXT_CHECK(context, registerFn(&token, &wrongMinor) == NOVA_EXT_ERR_ABI_MISMATCH);
        NovaLanguageTableV1 emptyName = *table;
        emptyName.language_name_len = 0u;
        NOVA_EXT_CHECK(context, registerFn(&token, &emptyName) == NOVA_EXT_ERR_INVALID_ARGUMENT);
        NOVA_EXT_CHECK(context, registerFn(&token, nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
        NOVA_EXT_CHECK(context, host.registered_count == 1u);
        NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == table);
    }
    NovaValue one = IntValue(1);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", &one, 1u, &result) == NOVA_EXT_OK &&
                                   result.int_value == 41);
    /* Guard signed overflow on counter == INT64_MAX without mutating score. */
    const NovaValue maxCounter = IntValue(INT64_MAX);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "counter", &maxCounter) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", &one, 1u, &result) ==
                                   NOVA_EXT_ERR_OUT_OF_CAPACITY);
    NOVA_EXT_CHECK(context, GetProperty(table, instance, "score", &result) == NOVA_EXT_OK &&
                                   result.int_value == 41);

    table->destroy(instance, table->user_data);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                                   NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, host.registered_count == 0u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                   NOVA_EXT_ERR_NOT_FOUND);

    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&host, &info, &nova_mock_extension_entry) == NOVA_EXT_OK);
    const NovaLanguageTableV1* reloaded = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    NOVA_EXT_CHECK(context, reloaded != nullptr && host.registered_count == 1u);
    if (reloaded != nullptr) {
        void* secondInstance = reloaded->create(reloaded->user_data);
        NOVA_EXT_CHECK(context, secondInstance != nullptr &&
                                       NovaExtensionHost_ActiveAllocCount(&host) == 1u);
        NOVA_EXT_CHECK(context, GetProperty(reloaded, secondInstance, "score", &result) == NOVA_EXT_OK &&
                                       result.int_value == 0);
        reloaded->destroy(secondInstance, reloaded->user_data);
        NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u);
    }
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, host.registered_count == 0u);
}

/* ---- Hardening helpers & cases: multi-module, partial-failure rollback, cross-gen token & unload ---- */

void* StubLangCreate(void*) { return nullptr; }
void StubLangDestroy(void*, void*) {}
int32_t StubLangCall(void*, void*, const char*, uint32_t, const NovaValue*, uint32_t, NovaValue*) {
    return NOVA_EXT_OK;
}
int32_t StubLangGet(void*, void*, const char*, uint32_t, NovaValue*) { return NOVA_EXT_OK; }
int32_t StubLangSet(void*, void*, const char*, uint32_t, const NovaValue*) { return NOVA_EXT_OK; }
int32_t StubLangSnapshot(void*, void*, uint8_t*, uint32_t, uint32_t*) { return NOVA_EXT_OK; }
int32_t StubLangRestore(void*, void*, const uint8_t*, uint32_t) { return NOVA_EXT_OK; }

NovaLanguageTableV1 MakeStubTable(const char* name, const char* ext, void* userData = nullptr) {
    NovaLanguageTableV1 t;
    memset(&t, 0, sizeof(t));
    t.struct_size = static_cast<uint32_t>(sizeof(NovaLanguageTableV1));
    t.abi_major = NOVA_EXT_ABI_MAJOR;
    t.abi_minor = NOVA_EXT_ABI_MINOR;
    t.language_name = name;
    t.language_name_len = TextLength(name);
    t.extension = ext;
    t.extension_len = TextLength(ext);
    t.user_data = userData;
    t.create = &StubLangCreate;
    t.destroy = &StubLangDestroy;
    t.call = &StubLangCall;
    t.get = &StubLangGet;
    t.set = &StubLangSet;
    t.snapshot = &StubLangSnapshot;
    t.restore = &StubLangRestore;
    return t;
}

bool AllUnusedLanguageSlotsAreZero(const NovaExtensionHost* host) {
    for (uint32_t i = 0; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        const NovaRegisteredLanguage* slot = &host->languages[i];
        if (slot->in_use == 0u) {
            const unsigned char* bytes = reinterpret_cast<const unsigned char*>(slot);
            for (size_t b = 0; b < sizeof(*slot); ++b) {
                if (bytes[b] != 0u) {
                    return false;
                }
            }
        }
    }
    return true;
}

int32_t PartialFailMultiLangEntry(const NovaExtensionInitInfo* info) {
    NovaLanguageRegisterFn regFn =
            reinterpret_cast<NovaLanguageRegisterFn>(info->get_proc_address("nova_language_register_v1"));
    NovaAllocFn allocFn = reinterpret_cast<NovaAllocFn>(info->get_proc_address("nova_alloc_v1"));
    NovaFreeFn freeFn = reinterpret_cast<NovaFreeFn>(info->get_proc_address("nova_free_v1"));
    NovaReportErrorFn reportFn = reinterpret_cast<NovaReportErrorFn>(info->get_proc_address("nova_report_error_v1"));
    if (regFn == nullptr || allocFn == nullptr || freeFn == nullptr || reportFn == nullptr) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    int dummyTag1 = 1;
    int dummyTag2 = 2;
    NovaLanguageTableV1 lang1 = MakeStubTable("partial-lang-1", "p1", &dummyTag1);
    NovaLanguageTableV1 lang2 = MakeStubTable("partial-lang-2", "p2", &dummyTag2);
    if (regFn(info->library_token, &lang1) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (regFn(info->library_token, &lang2) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    void* tempAlloc = nullptr;
    void* leakedAlloc = nullptr;
    if (allocFn(info->library_token, 11u, 64u, 16u, &tempAlloc) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (allocFn(info->library_token, 11u, 192u, 32u, &leakedAlloc) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    /* Free one of the two allocations before failing to verify rollback does NOT double-free! */
    if (freeFn(info->library_token, 11u, tempAlloc) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    /* Third registration fails with missing callback. */
    NovaLanguageTableV1 lang3 = MakeStubTable("partial-lang-3", "p3");
    lang3.restore = nullptr;
    int32_t st = regFn(info->library_token, &lang3);
    if (st != NOVA_EXT_OK) {
        (void)reportFn(info->library_token, "partial-lang-3 missing restore callback", 39u, st);
        return st;
    }
    return NOVA_EXT_OK;
}

uint32_t g_sentinelEntryCalls = 0u;

int32_t SentinelBoundaryEntry(const NovaExtensionInitInfo* info) {
    (void)info;
    g_sentinelEntryCalls += 1u;
    return NOVA_EXT_OK;
}

NOVA_EXT_NOINLINE void Harden01MultiModuleRegistrationAndCapacity(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaExtensionToken token;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &token) == &token);

    static const char* kNames[NOVA_EXT_MAX_LANGUAGES] = {
            "lang-0", "lang-1", "lang-2", "lang-3", "lang-4", "lang-5", "lang-6", "lang-7",
    };
    static const char* kExts[NOVA_EXT_MAX_LANGUAGES] = {
            "l0", "l1", "l2", "l3", "l4", "l5", "l6", "l7",
    };

    /* Fill all 8 language slots. */
    for (uint32_t i = 0; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        NovaLanguageTableV1 tbl = MakeStubTable(kNames[i], kExts[i]);
        NOVA_EXT_CHECK(context, nova_language_register_v1(&token, &tbl) == NOVA_EXT_OK);
    }
    NOVA_EXT_CHECK(context, host.registered_count == NOVA_EXT_MAX_LANGUAGES);

    /* 9th registration fails with OUT_OF_CAPACITY without disturbing existing 8 slots. */
    NovaLanguageTableV1 overflowTbl = MakeStubTable("lang-overflow", "ov");
    NOVA_EXT_CHECK(context, nova_language_register_v1(&token, &overflowTbl) == NOVA_EXT_ERR_OUT_OF_CAPACITY);
    NOVA_EXT_CHECK(context, host.registered_count == NOVA_EXT_MAX_LANGUAGES);

    /* Unregister middle slot (#3), verify duplicate unregister fails cleanly, then reuse freed slot. */
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, kNames[3], TextLength(kNames[3])) ==
                                    NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, host.registered_count == NOVA_EXT_MAX_LANGUAGES - 1u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, kNames[3], TextLength(kNames[3])) == nullptr);
    NOVA_EXT_CHECK(context, AllUnusedLanguageSlotsAreZero(&host));
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, kNames[3], TextLength(kNames[3])) ==
                                    NOVA_EXT_ERR_NOT_FOUND);
    NOVA_EXT_CHECK(context, host.registered_count == NOVA_EXT_MAX_LANGUAGES - 1u);

    /* Reuse freed slot with a new module. */
    NovaLanguageTableV1 reused = MakeStubTable("lang-reused", "ru");
    NOVA_EXT_CHECK(context, nova_language_register_v1(&token, &reused) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, host.registered_count == NOVA_EXT_MAX_LANGUAGES);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, "lang-reused", 11u) != nullptr);

    /* Unregister all remaining modules and verify zero residue. */
    for (uint32_t i = 0; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        if (i == 3u) {
            continue;
        }
        NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, kNames[i], TextLength(kNames[i])) ==
                                        NOVA_EXT_OK);
    }
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, "lang-reused", 11u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, host.registered_count == 0u);
    NOVA_EXT_CHECK(context, AllUnusedLanguageSlotsAreZero(&host));
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, "lang-reused", 11u) == NOVA_EXT_ERR_NOT_FOUND);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, nullptr, 4u) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, "x", 0u) == NOVA_EXT_ERR_INVALID_ARGUMENT);
}

NOVA_EXT_NOINLINE void Harden02PartialFailureRollbackAndMockIsolation(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaExtensionToken token;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &token) == &token);
    NovaExtensionInitInfo info;
    NOVA_EXT_CHECK(context, LoadMock(&host, &token, &info) == NOVA_EXT_OK);

    /* Baseline language + baseline allocation active before failing extension loads. */
    const NovaLanguageTableV1* baselineTbl = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    NOVA_EXT_CHECK(context, baselineTbl != nullptr && host.registered_count == 1u);
    void* baselineAlloc = nullptr;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&token, 5u, 48u, 16u, &baselineAlloc) == NOVA_EXT_OK &&
                                    baselineAlloc != nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 1u &&
                                    NovaExtensionHost_ActiveAllocBytes(&host) == 48u);

    /* Invoke multi-language entry that registers 2 languages, allocates 2 blocks (frees 1), then fails on 3rd. */
    const int32_t st = NovaExtensionHost_InvokeEntry(&host, &info, &PartialFailMultiLangEntry);
    NOVA_EXT_CHECK(context, st == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, ContainsText(NovaExtensionHost_Diagnostic(&host), "partial-lang-3"));

    /* Partial registrations MUST be completely rolled back with zero dangling slots/callbacks. */
    NOVA_EXT_CHECK(context, host.registered_count == 1u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, "partial-lang-1", 14u) == nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, "partial-lang-2", 14u) == nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, "partial-lang-3", 14u) == nullptr);
    NOVA_EXT_CHECK(context, AllUnusedLanguageSlotsAreZero(&host));

    /* All allocations from failed entry MUST be rolled back; baseline allocation untouched! */
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 1u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocBytes(&host) == 48u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == baselineTbl);

    /* Failed second nova_mock_extension_entry (duplicate OR second host with revoked token) MUST NOT clobber
     * active mock runtime on host! */
    const uint32_t tracesBeforeDup = NovaExtensionHost_TraceCount(&host);
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&host, &info, &nova_mock_extension_entry) ==
                                    NOVA_EXT_ERR_ALREADY_EXISTS);
    NOVA_EXT_CHECK(context, NovaExtensionHost_TraceCount(&host) == tracesBeforeDup);

    HostBox hostBBox;
    NovaExtensionHost& hostB = hostBBox.Ref();
    NovaExtensionToken tokB;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&hostB, &tokB) == &tokB);
    NovaExtensionInitInfo infoB;
    NovaExtensionHost_FillInitInfo(&hostB, &tokB, &infoB);
    NovaExtensionHost_RevokeToken(&hostB, &tokB);
    NOVA_EXT_CHECK(context, nova_mock_extension_entry(&infoB) == NOVA_EXT_ERR_INVALID_TOKEN);

    /* Host A's active mock table must still create, call, and destroy cleanly with zero leak! */
    void* inst = baselineTbl != nullptr ? baselineTbl->create(baselineTbl->user_data) : nullptr;
    NOVA_EXT_CHECK(context, inst != nullptr);
    if (inst != nullptr && baselineTbl != nullptr) {
        NovaValue delta = IntValue(7);
        NovaValue out;
        NOVA_EXT_CHECK(context, CallLanguage(baselineTbl, inst, "add_score", &delta, 1u, &out) == NOVA_EXT_OK &&
                                        out.int_value == 7);
        baselineTbl->destroy(inst, baselineTbl->user_data);
    }
    NOVA_EXT_CHECK(context, nova_free_v1(&token, 5u, baselineAlloc) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, host.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                                    NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
}

NOVA_EXT_NOINLINE void Harden03CrossGenerationTokensDynamicUnloadAndAbiGuards(TestContext& context) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();

    /* 1. Multi-generation token lifecycle: revoking stale/foreign/already-revoked token MUST NOT kill active token! */
    NovaExtensionToken tokGen1;
    NovaExtensionToken tokGen2;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &tokGen1) == &tokGen1);
    const uint64_t firstGeneration = tokGen1.generation;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &tokGen1) == nullptr);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveToken(&host) == &tokGen1 &&
                                   tokGen1.generation == firstGeneration && host.token_generation == firstGeneration);
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &tokGen2) == &tokGen2);
    NOVA_EXT_CHECK(context, tokGen2.generation > tokGen1.generation);

    /* Stale gen1 token rejected across every host entry point. */
    void* denied = nullptr;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&tokGen1, 1u, 16u, 8u, &denied) == NOVA_EXT_ERR_INVALID_TOKEN &&
                                    denied == nullptr);
    NovaLanguageTableV1 probeTbl = MakeStubTable("stale-tok-lang", "st");
    NOVA_EXT_CHECK(context, nova_language_register_v1(&tokGen1, &probeTbl) == NOVA_EXT_ERR_INVALID_TOKEN);

    /* Revoke stale tokGen1 twice AND revoke a foreign host token -> active tokGen2 MUST stay alive! */
    NovaExtensionHost_RevokeToken(&host, &tokGen1);
    NovaExtensionHost_RevokeToken(&host, &tokGen1);
    NOVA_EXT_CHECK(context, tokGen1.magic == 0u && tokGen1.generation == 0u && tokGen1.host == nullptr);

    HostBox foreignHostBox;
    NovaExtensionHost& foreignHost = foreignHostBox.Ref();
    NovaExtensionToken foreignTok;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&foreignHost, &foreignTok) == &foreignTok);
    NovaExtensionHost_RevokeToken(&host, &foreignTok);
    /* Neither host's active token nor foreignHost's active token was harmed! */
    void* okPtr = nullptr;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&tokGen2, 1u, 32u, 16u, &okPtr) == NOVA_EXT_OK && okPtr != nullptr);
    NOVA_EXT_CHECK(context, nova_free_v1(&tokGen2, 1u, okPtr) == NOVA_EXT_OK);
    void* foreignPtr = nullptr;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&foreignTok, 1u, 16u, 8u, &foreignPtr) == NOVA_EXT_OK &&
                                    foreignPtr != nullptr);
    NOVA_EXT_CHECK(context, nova_free_v1(&foreignTok, 1u, foreignPtr) == NOVA_EXT_OK);

    /* Forged copy of active tokGen2 at a different address is rejected. */
    NovaExtensionToken forgedCopy = tokGen2;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&forgedCopy, 1u, 16u, 8u, &denied) == NOVA_EXT_ERR_INVALID_TOKEN);
    const uint64_t generation = tokGen2.generation;
    tokGen2.generation = firstGeneration;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&tokGen2, 1u, 16u, 8u, &denied) == NOVA_EXT_ERR_INVALID_TOKEN);
    tokGen2.generation = generation;

    /* Cross-host token passed to host's InvokeEntry is rejected without invoking entry. */
    g_sentinelEntryCalls = 0u;
    NovaExtensionInitInfo foreignInfo;
    NovaExtensionHost_FillInitInfo(&foreignHost, &foreignTok, &foreignInfo);
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&host, &foreignInfo, &SentinelBoundaryEntry) ==
                                    NOVA_EXT_ERR_INVALID_TOKEN);
    NOVA_EXT_CHECK(context, g_sentinelEntryCalls == 0u);

    /* 2. Host-side ABI boundary validation in InvokeEntry before entry runs. */
    NovaExtensionInitInfo info;
    NovaExtensionHost_FillInitInfo(&host, &tokGen2, &info);
    NovaExtensionInitInfo badMajor = info;
    badMajor.abi_major = 2u;
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&host, &badMajor, &SentinelBoundaryEntry) ==
                                    NOVA_EXT_ERR_ABI_MISMATCH);
    NovaExtensionInitInfo badMinor = info;
    badMinor.abi_minor = NOVA_EXT_ABI_MINOR + 1u;
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&host, &badMinor, &SentinelBoundaryEntry) ==
                                    NOVA_EXT_ERR_ABI_MISMATCH);
    NovaExtensionInitInfo nullGetProc = info;
    nullGetProc.get_proc_address = nullptr;
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&host, &nullGetProc, &SentinelBoundaryEntry) ==
                                    NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_EXT_CHECK(context, g_sentinelEntryCalls == 0u);

    /* 3. Embedded NUL in extension, malformed string NovaValue clone, and alloc table full/overflow safety. */
    NovaLanguageTableV1 nulExt = MakeStubTable("nul-ext-lang", "ab");
    nulExt.extension = "a\0b";
    nulExt.extension_len = 3u;
    NOVA_EXT_CHECK(context, nova_language_register_v1(&tokGen2, &nulExt) == NOVA_EXT_ERR_INVALID_ENCODING);

    NovaValue badStrVal = StringValue(nullptr, 5u);
    NovaValue dstVal;
    memset(&dstVal, 0, sizeof(dstVal));
    NOVA_EXT_CHECK(context, nova_value_clone_v1(&tokGen2, &dstVal, &badStrVal) == NOVA_EXT_ERR_INVALID_ARGUMENT);

    void* bulkAllocs[NOVA_EXT_MAX_ALLOCATIONS] = {};
    for (uint32_t i = 0; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
        NOVA_EXT_CHECK(context, nova_alloc_v1(&tokGen2, 3u, 16u, 8u, &bulkAllocs[i]) == NOVA_EXT_OK);
    }
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == NOVA_EXT_MAX_ALLOCATIONS);
    void* extraAlloc = nullptr;
    NOVA_EXT_CHECK(context, nova_alloc_v1(&tokGen2, 3u, 16u, 8u, &extraAlloc) == NOVA_EXT_ERR_OUT_OF_CAPACITY &&
                                    extraAlloc == nullptr);
    for (uint32_t i = 0; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
        NOVA_EXT_CHECK(context, nova_free_v1(&tokGen2, 3u, bulkAllocs[i]) == NOVA_EXT_OK);
    }
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                                    NovaExtensionHost_ActiveAllocBytes(&host) == 0u);

    /* 4. Repeated dynamic load -> use -> destroy -> unregister -> revoke -> reload cycles (zero leaks). */
    NovaExtensionHost_RevokeToken(&host, &tokGen2);
    for (uint32_t cycle = 0; cycle < 3u; ++cycle) {
        NovaExtensionToken cycleTok;
        NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &cycleTok) == &cycleTok);
        NovaExtensionInitInfo cycleInfo;
        NOVA_EXT_CHECK(context, LoadMock(&host, &cycleTok, &cycleInfo) == NOVA_EXT_OK);
        const NovaLanguageTableV1* tbl = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
        NOVA_EXT_CHECK(context, tbl != nullptr && host.registered_count == 1u);
        if (tbl != nullptr) {
            void* inst = tbl->create(tbl->user_data);
            NOVA_EXT_CHECK(context, inst != nullptr && NovaExtensionHost_ActiveAllocCount(&host) == 1u);
            if (inst != nullptr) {
                NovaValue arg = IntValue(static_cast<int64_t>(cycle + 1u) * 10);
                NovaValue res;
                NOVA_EXT_CHECK(context, CallLanguage(tbl, inst, "add_score", &arg, 1u, &res) == NOVA_EXT_OK &&
                                                res.int_value == static_cast<int64_t>(cycle + 1u) * 10);
                tbl->destroy(inst, tbl->user_data);
            }
        }
        NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                        NOVA_EXT_OK);
        NovaExtensionHost_RevokeToken(&host, &cycleTok);
        NOVA_EXT_CHECK(context, host.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                                        NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
        NOVA_EXT_CHECK(context, AllUnusedLanguageSlotsAreZero(&host));
    }
}

/* InvokeEntry is synchronous. Its C entry signature has no test context argument. */
TestContext* g_entryChecks = nullptr;

int32_t TryMutatingBaseline(const NovaExtensionInitInfo* info) {
    TestContext& context = *g_entryChecks;
    NovaExtensionToken* token = static_cast<NovaExtensionToken*>(info->library_token);
    NovaExtensionHost* host = token->host;
    NOVA_EXT_CHECK(context, NovaExtensionHost_FindLanguage(host, NOVA_MOCK_LANGUAGE_NAME, 8u) == nullptr);
    NOVA_EXT_CHECK(context, nova_free_v1(token, NOVA_MOCK_OWNER_DOMAIN, host->allocations[0].user_ptr) ==
                                    NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(host, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                    NOVA_EXT_ERR_INVALID_STATE);
    NovaExtensionInitInfo nested = *info;
    g_sentinelEntryCalls = 0u;
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(host, &nested, &SentinelBoundaryEntry) ==
                                    NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, g_sentinelEntryCalls == 0u);
    NovaExtensionToken replacement{};
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(host, &replacement) == nullptr);
    NovaExtensionHost_RevokeToken(host, token);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveToken(host) == token);
    return NOVA_EXT_ERR_INVALID_STATE;
}

int32_t RejectAfterRegistrationAndAllocation(const NovaExtensionInitInfo* info) {
    TestContext& context = *g_entryChecks;
    const NovaLanguageTableV1 table = MakeStubTable("candidate", "cand");
    NOVA_EXT_CHECK(context, nova_language_register_v1(info->library_token, &table) == NOVA_EXT_OK);
    void* ptr = nullptr;
    NOVA_EXT_CHECK(context, nova_alloc_v1(info->library_token, 11u, 96u, 16u, &ptr) == NOVA_EXT_OK && ptr != nullptr);
    NOVA_EXT_CHECK(context, nova_report_error_v1(info->library_token, "first error", 11u,
                                               NOVA_EXT_ERR_INVALID_ENCODING) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, nova_report_error_v1(info->library_token, "second error", 12u,
                                               NOVA_EXT_ERR_INVALID_STATE) == NOVA_EXT_OK);
    return NOVA_EXT_ERR_INVALID_STATE;
}

int32_t ExhaustLanguages(const NovaExtensionInitInfo* info) {
    TestContext& context = *g_entryChecks;
    const NovaExtensionHost* host = static_cast<NovaExtensionToken*>(info->library_token)->host;
    for (uint32_t i = 1u; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        const char name[] = {'l', static_cast<char>('0' + i), '\0'};
        const NovaLanguageTableV1 table = MakeStubTable(name, name);
        NOVA_EXT_CHECK(context, nova_language_register_v1(info->library_token, &table) == NOVA_EXT_OK);
    }
    NOVA_EXT_CHECK(context, host->registered_count == 8u);
    const NovaLanguageTableV1 extra = MakeStubTable("overflow", "over");
    return nova_language_register_v1(info->library_token, &extra);
}

int32_t ExhaustAllocations(const NovaExtensionInitInfo* info) {
    TestContext& context = *g_entryChecks;
    const NovaExtensionHost* host = static_cast<NovaExtensionToken*>(info->library_token)->host;
    const uint32_t oldBytes = NovaExtensionHost_ActiveAllocBytes(host);
    for (uint32_t i = 1u; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
        void* ptr = nullptr;
        NOVA_EXT_CHECK(context, nova_alloc_v1(info->library_token, 11u, 16u, 8u, &ptr) == NOVA_EXT_OK && ptr != nullptr);
    }
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(host) == 64u &&
                                   NovaExtensionHost_ActiveAllocBytes(host) == oldBytes + 63u * 16u);
    void* extra = nullptr;
    const int32_t status = nova_alloc_v1(info->library_token, 11u, 16u, 8u, &extra);
    NOVA_EXT_CHECK(context, extra == nullptr);
    return status;
}

NOVA_EXT_NOINLINE void CheckSameGenerationFailure(TestContext& context, NovaExtensionEntryFn entry, int32_t expected) {
    HostBox hostBox;
    NovaExtensionHost& host = hostBox.Ref();
    NovaExtensionToken token;
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&host, &token) == &token);
    NovaExtensionInitInfo info;
    NOVA_EXT_CHECK(context, LoadMock(&host, &token, &info) == NOVA_EXT_OK);
    const NovaLanguageTableV1* table = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    void* instance = table != nullptr ? table->create(table->user_data) : nullptr;
    NOVA_EXT_CHECK(context, instance != nullptr);
    if (instance == nullptr) {
        return;
    }
    const NovaValue initial = IntValue(37);
    NOVA_EXT_CHECK(context, SetProperty(table, instance, "score", &initial) == NOVA_EXT_OK);
    const uint64_t generation = token.generation;
    const uint64_t order = host.next_registration_order;
    const uint32_t bytes = NovaExtensionHost_ActiveAllocBytes(&host);
    NOVA_EXT_CHECK(context, bytes > 0u && host.allocations[0].user_ptr == instance);

    g_entryChecks = &context;
    const int32_t status = NovaExtensionHost_InvokeEntry(&host, &info, entry);
    g_entryChecks = nullptr;
    NOVA_EXT_CHECK(context, status == expected && host.last_status == expected);
    if (entry == &RejectAfterRegistrationAndAllocation) {
        NOVA_EXT_CHECK(context, ContainsText(NovaExtensionHost_Diagnostic(&host), "first error"));
    }
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveToken(&host) == &token && token.generation == generation);
    NOVA_EXT_CHECK(context, host.next_registration_order == order && host.registered_count == 1u &&
                                   AllUnusedLanguageSlotsAreZero(&host));
    const bool retained = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == table &&
                          host.allocations[0].in_use && host.allocations[0].user_ptr == instance &&
                          host.allocations[0].owner_domain == NOVA_MOCK_OWNER_DOMAIN;
    NOVA_EXT_CHECK(context, retained && NovaExtensionHost_ActiveAllocCount(&host) == 1u &&
                                   NovaExtensionHost_ActiveAllocBytes(&host) == bytes);
    if (!retained) {
        return;
    }
    const NovaValue delta = IntValue(5);
    NovaValue result{};
    NOVA_EXT_CHECK(context, CallLanguage(table, instance, "add_score", &delta, 1u, &result) == NOVA_EXT_OK &&
                                   result.int_value == 42);
    table->destroy(instance, table->user_data);
    NOVA_EXT_CHECK(context, NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                                   NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    NovaExtensionHost_RevokeToken(&host, &token);
}

NOVA_EXT_NOINLINE void C21SameGenerationRollback(TestContext& context) {
    CheckSameGenerationFailure(context, &TryMutatingBaseline, NOVA_EXT_ERR_INVALID_STATE);
    CheckSameGenerationFailure(context, &RejectAfterRegistrationAndAllocation, NOVA_EXT_ERR_INVALID_ENCODING);
    CheckSameGenerationFailure(context, &ExhaustLanguages, NOVA_EXT_ERR_OUT_OF_CAPACITY);
    CheckSameGenerationFailure(context, &ExhaustAllocations, NOVA_EXT_ERR_OUT_OF_CAPACITY);
}


struct ImageTrace {
    NovaExtensionToken* token = nullptr;
    NovaExtensionHost* host = nullptr;
    uint32_t created = 0;
    uint32_t destroyed = 0;
    uint32_t releases = 0;
    bool failDestroy = false;
    bool failRelease = false;
    bool clean = false;
};

void* TraceCreate(void* data) {
    auto& trace = *static_cast<ImageTrace*>(data);
    void* ptr = nullptr;
    if (nova_alloc_v1(trace.token, 7u, sizeof(uint32_t), 4u, &ptr) != NOVA_EXT_OK) {
        return nullptr;
    }
    *static_cast<uint32_t*>(ptr) = ++trace.created;
    return ptr;
}

int32_t TraceRestore(void*, void*, const uint8_t* bytes, uint32_t n) {
    return n == 1u && bytes[0] == 1u ? NOVA_EXT_OK : NOVA_EXT_ERR_INVALID_ENCODING;
}

void TraceDestroy(void* instance, void* data) {
    auto& trace = *static_cast<ImageTrace*>(data);
    trace.destroyed = trace.destroyed * 10u + *static_cast<uint32_t*>(instance);
    if (nova_free_v1(trace.token, 7u, instance) != NOVA_EXT_OK) {
        trace.destroyed = 999u;
    }
    if (trace.failDestroy) {
        trace.failDestroy = false;
        nova_report_error_v1(trace.token, "destroy", 7u, NOVA_EXT_ERR_INVALID_STATE);
    }
}

int32_t ReleaseImage(void* handle) {
    auto& trace = *static_cast<ImageTrace*>(handle);
    ++trace.releases;
    trace.clean = trace.host->active_token == nullptr && trace.host->registered_count == 0u &&
                  trace.host->active_alloc_count == 0u && trace.host->active_alloc_bytes == 0u;
    if (trace.failRelease) {
        trace.failRelease = false;
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    trace.host = nullptr;
    trace.token = nullptr;
    return NOVA_EXT_OK;
}

ImageTrace first;
ImageTrace second;

int32_t EnterImage(const NovaExtensionInitInfo* info, ImageTrace& trace) {
    trace.token = static_cast<NovaExtensionToken*>(info->library_token);
    trace.host = trace.token->host;
    NovaLanguageTableV1 table = MakeStubTable("test", "x", &trace);
    table.create = TraceCreate;
    table.destroy = TraceDestroy;
    table.restore = TraceRestore;
    void* orphan = nullptr;
    const int32_t status = nova_alloc_v1(trace.token, 9u, 12u, 4u, &orphan);
    return status == NOVA_EXT_OK ? nova_language_register_v1(trace.token, &table) : status;
}

int32_t EnterFirst(const NovaExtensionInitInfo* info) { return EnterImage(info, first); }
int32_t EnterSecond(const NovaExtensionInitInfo* info) { return EnterImage(info, second); }

constexpr char kPreparePrefix[] = "prepare status -2147483648 after 0 creates: ";
constexpr size_t kDetailRoom = NOVA_EXT_DIAGNOSTIC_CAPACITY - sizeof(kPreparePrefix);

int32_t EnterLongReport(const NovaExtensionInitInfo* info) {
    first.token = static_cast<NovaExtensionToken*>(info->library_token);
    first.host = first.token->host;
    char detail[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    memset(detail, 'x', sizeof(detail));
    memcpy(detail + kDetailRoom - 1u, "\xe8\xaf\x8a", 3u);
    return nova_report_error_v1(first.token, detail, sizeof(detail), INT32_MIN);
}

int32_t CheckInitTail(const NovaExtensionInitInfo* info) {
    return info->struct_size == sizeof(*info) ? NOVA_EXT_OK : NOVA_EXT_ERR_INVALID_STATE;
}

NOVA_EXT_NOINLINE void C21Replacement(TestContext& context) {
    HostBox rawBox;
    NovaExtensionHost& raw = rawBox.Ref();
    NovaExtensionToken storage{};
    NovaExtensionPin pin{};
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&raw, &storage) == &storage);
    NOVA_EXT_CHECK(context, NovaExtension_Pin(&storage, &pin) == NOVA_EXT_OK);
    NovaExtensionToken next{};
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&raw, &next) == &next);
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&raw, &storage) == nullptr);
    NovaExtensionHost_RevokeToken(&raw, &storage);
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&raw, &storage) == nullptr);
    NOVA_EXT_CHECK(context, raw.active_token == &next);
    NOVA_EXT_CHECK(context, NovaExtension_Unpin(&pin) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(&raw, &storage) == &storage);
    struct {
        NovaExtensionInitInfo prefix;
        uint8_t extra[16];
    } extended{};
    NovaExtensionHost_FillInitInfo(&raw, &storage, &extended.prefix);
    extended.prefix.struct_size = sizeof(extended);
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntry(&raw, &extended.prefix, CheckInitTail) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, extended.prefix.struct_size == sizeof(extended));
    NovaExtensionHost_RevokeToken(&raw, &storage);

    const NovaExtensionIdentity identity{1u, 0u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaExtensionSlot slot{};
    first = {};
    second = {};
    NovaExtensionImage a{EnterFirst, identity, &first, ReleaseImage};
    NovaExtensionImage b{EnterSecond, identity, &second, ReleaseImage};
    const uint8_t good = 1u;
    const uint8_t bad = 0u;
    NovaExtensionState states[] = {{"test", 4u, &good, 1u}, {"test", 4u, &good, 1u}};
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &a, states, 2u, 0u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Stop(&slot) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Publish(&slot, 0u) == NOVA_EXT_OK);
    if (!slot.active) {
        return;
    }
    const auto* original = slot.active;
    NovaExtensionImage aliased{EnterFirst, identity, &second, ReleaseImage};
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &aliased, states, 2u, 3u) ==
                                    NOVA_EXT_ERR_INVALID_STATE && aliased.library == &second);
    states[1].bytes = &bad;
    second.failRelease = true;
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &b, states, 2u, 3u) ==
                                    NOVA_EXT_ERR_INVALID_ENCODING);
    NOVA_EXT_CHECK(context, slot.active == original && slot.retired && slot.cleanup_status == NOVA_EXT_ERR_OUT_OF_MEMORY);
    NOVA_EXT_CHECK(context, second.destroyed == 21u && second.clean && second.releases == 1u);
    NovaExtensionLease old{};
    NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 0u, &old) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Return(&old) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Cleanup(&slot) == NOVA_EXT_OK && second.releases == 2u);
    states[1].bytes = &good;
    second = {};
    b.library = &second;
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &b, states, 2u, 3u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Stop(&slot) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Publish(&slot, 4u) == NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, NovaExtension_Abort(&slot) == NOVA_EXT_OK && !slot.stopped && slot.active == original);
    NOVA_EXT_CHECK(context, second.clean && second.destroyed == 21u && first.destroyed == 0u);
    second = {};
    b.library = &second;
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &b, states, 2u, 4u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 0u, &old) == NOVA_EXT_OK);
#if defined(__EMSCRIPTEN__)
    const double start = emscripten_get_now();
#endif
    NOVA_EXT_CHECK(context, NovaExtension_Stop(&slot) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Drain(&slot) == NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, NovaExtension_Return(&old) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Drain(&slot) == NOVA_EXT_OK);
#if defined(__EMSCRIPTEN__)
    const double drained = emscripten_get_now();
#endif
    NOVA_EXT_CHECK(context, NovaExtension_Publish(&slot, 4u) == NOVA_EXT_OK && slot.revision == 2u);
#if defined(__EMSCRIPTEN__)
    const double published = emscripten_get_now();
    printf("C21_COST host=%u token=%u slot=%u lease=%u stack=%u drain_one_ms=%.6f publish_ms=%.6f\n",
           static_cast<unsigned>(sizeof(raw)), static_cast<unsigned>(sizeof(storage)),
           static_cast<unsigned>(sizeof(slot)), static_cast<unsigned>(sizeof(old)),
           static_cast<unsigned>(emscripten_stack_get_base() - emscripten_stack_get_end()),
           drained - start, published - drained);
#endif
    first.failDestroy = true;
    first.failRelease = true;
    NOVA_EXT_CHECK(context, NovaExtension_Cleanup(&slot) == NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, first.destroyed == 2u && first.releases == 0u && first.host &&
                                    first.host->active_token == first.token && first.host->registered_count == 1u);
    NOVA_EXT_CHECK(context, NovaExtension_Publish(&slot, 4u) == NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, NovaExtension_Cleanup(&slot) == NOVA_EXT_ERR_OUT_OF_MEMORY);
    NOVA_EXT_CHECK(context, first.destroyed == 21u && first.clean && first.releases == 1u && slot.retired);
    NOVA_EXT_CHECK(context, NovaExtension_Cleanup(&slot) == NOVA_EXT_OK && first.releases == 2u && !slot.retired);
    NOVA_EXT_CHECK(context, NovaExtension_Cleanup(&slot) == NOVA_EXT_OK && first.releases == 2u && slot.revision == 2u);
    NovaExtensionLease current{};
    NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 1u, &current) == NOVA_EXT_OK);
    NovaExtensionLease staleLeaseCopy = current;
    NOVA_EXT_CHECK(context, NovaExtension_Unload(&slot) == NOVA_EXT_ERR_INVALID_STATE && slot.stopped);
    NOVA_EXT_CHECK(context, NovaExtension_Return(&current) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Return(&current) == NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, NovaExtension_Unload(&slot) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, second.clean && second.destroyed == 21u && second.releases == 1u);
    /* Returning a lease pointing at an already-freed generation must fail closed without UAF. */
    NOVA_EXT_CHECK(context, NovaExtension_Return(&staleLeaseCopy) == NOVA_EXT_ERR_INVALID_STATE);

    /* Zero-instance generation (count == 0, states == nullptr) + clean unload. */
    first = {};
    NovaExtensionImage emptyImage{EnterFirst, identity, &first, ReleaseImage};
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &emptyImage, nullptr, 0u, 5u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Stop(&slot) == NOVA_EXT_OK && NovaExtension_Drain(&slot) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Publish(&slot, 5u) == NOVA_EXT_OK);
    NovaExtensionLease missingLease{};
    NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 0u, &missingLease) == NOVA_EXT_ERR_NOT_FOUND);
    NOVA_EXT_CHECK(context, NovaExtension_Unload(&slot) == NOVA_EXT_OK && first.clean && first.releases == 1u);

    /* Failure on the final (sole) instance's destroy must still complete cleanup cleanly on retry. */
    first = {};
    NovaExtensionImage singleImage{EnterFirst, identity, &first, ReleaseImage};
    NovaExtensionState oneState = {"test", 4u, &good, 1u};
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &singleImage, &oneState, 1u, 6u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Stop(&slot) == NOVA_EXT_OK && NovaExtension_Drain(&slot) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Publish(&slot, 6u) == NOVA_EXT_OK);
    first.failDestroy = true;
    NOVA_EXT_CHECK(context, NovaExtension_Unload(&slot) == NOVA_EXT_ERR_INVALID_STATE && slot.retired != nullptr);
    NOVA_EXT_CHECK(context, first.destroyed == 1u && first.releases == 0u);
    NOVA_EXT_CHECK(context, NovaExtension_Cleanup(&slot) == NOVA_EXT_OK && slot.retired == nullptr);
    /* Bounded instance count DoS guard in NovaExtension_Prepare. */
    first = {};
    NovaExtensionImage tooManyImage{EnterFirst, identity, &first, ReleaseImage};
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &tooManyImage, &oneState, 1025u, 7u) ==
                                    NOVA_EXT_ERR_OUT_OF_CAPACITY && tooManyImage.library == &first);
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &tooManyImage, &oneState, UINT32_MAX, 7u) ==
                                    NOVA_EXT_ERR_OUT_OF_CAPACITY && tooManyImage.library == &first);

    NovaExtensionImage longReport{EnterLongReport, identity, &first, ReleaseImage};
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &identity, &longReport, nullptr, 0u, 7u) == INT32_MIN);
    NOVA_EXT_CHECK(context, first.releases == 1u && first.clean && !slot.candidate && !slot.retired);
    char expected[NOVA_EXT_DIAGNOSTIC_CAPACITY]{};
    memcpy(expected, kPreparePrefix, sizeof(kPreparePrefix) - 1u);
    memset(expected + sizeof(kPreparePrefix) - 1u, 'x', kDetailRoom - 1u);
    NOVA_EXT_CHECK(context, memcmp(slot.diagnostic, expected, sizeof(expected) - 1u) == 0);
}

} // namespace

int main() {
    TestContext context;
    printf("NOVA_EXTENSION_TESTS start\n");
    printf("EXT_ABI_VALUES abi_major=%u abi_minor=%u init_required=%llu table_required=%llu\n",
           static_cast<unsigned>(NOVA_EXT_ABI_MAJOR), static_cast<unsigned>(NOVA_EXT_ABI_MINOR),
           static_cast<unsigned long long>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE),
           static_cast<unsigned long long>(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE));
    RunCase(context, "ABI-01 init info prefix/version negotiation and tokens", Abi01InitInfoNegotiationAndTokens);
    RunCase(context, "ABI-02 capability proc query and missing symbol diagnostics",
            Abi02ProcQueryAndMissingSymbolDiagnostics);
    RunCase(context, "ABI-03 owner alloc/free domain protocol and value clone/release", Abi03AllocFreeDomainProtocol);
    RunCase(context, "ABI-04 C99 Mock ScriptLanguage registration/calls/snapshot/unload",
            Abi04C99MockLanguageEndToEnd);
    RunCase(context, "HARDEN-01 multi-module registration, capacity, middle-slot reuse and duplicate unregister",
            Harden01MultiModuleRegistrationAndCapacity);
    RunCase(context, "HARDEN-02 partial registration failure rollback and mock runtime isolation",
            Harden02PartialFailureRollbackAndMockIsolation);
    RunCase(context, "HARDEN-03 cross-generation token guards, ABI boundary checks and dynamic reload zero-leak",
            Harden03CrossGenerationTokensDynamicUnloadAndAbiGuards);
    RunCase(context, "C21-01 same-generation rollback, first error, live instance and capacity",
            C21SameGenerationRollback);
    RunCase(context, "C21-01 isolated generations, stale baseline and cleanup retries", C21Replacement);
    RunCase(context, "C21-NEG-01 ABI version range and capability negotiation",
            nova_c21_tests::RunAbiRangeAndCapabilityNegotiation<TestContext>);
    RunCase(context, "C21-DEP-01 multi-plugin dependency graph ordering, cycles and manager lifecycle",
            nova_c21_tests::RunDependencyGraphAndManagerLifecycle<TestContext>);
    RunCase(context, "C21-UPG-01 transactional live v1->v2 upgrade, state migration and atomic rollback",
            nova_c21_tests::RunTransactionalLiveUpgradeSuccessAndRollback<TestContext>);
    printf("NOVA_EXTENSION_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases), static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    if (context.failures == 0) {
        printf("NOVA_EXTENSION_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_EXTENSION_TESTS FAIL\n");
    return 1;
}
