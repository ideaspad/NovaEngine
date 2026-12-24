#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abi_v1_versions.h"
#include "host_v1x_c99.h"
#include "mock_c99_lang.h"
#include "nova_extension_api.h"

#define NOVA_COMPAT_CHECK(ctx, ...) \
    (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

/* Cross-language C++20 compile-time layout & alignment freeze matching layout_freeze_c99.c. */
static_assert(offsetof(NovaExtensionInitInfo, struct_size) == offsetof(NovaExtensionInitInfoV1_1, struct_size));
static_assert(offsetof(NovaExtensionInitInfo, library_token) == offsetof(NovaExtensionInitInfoV1_1, library_token));
static_assert(offsetof(NovaExtensionInitInfo, reserved0) == offsetof(NovaExtensionInitInfoV1_1, reserved0));
static_assert(offsetof(NovaExtensionInitInfoV1_1, host_v11_flags) ==
              offsetof(NovaExtensionInitInfoV1_2, host_v11_flags));
static_assert(offsetof(NovaExtensionInitInfoV1_1, reserved_v11) == offsetof(NovaExtensionInitInfoV1_2, reserved_v11));
static_assert(NOVA_EXT_INIT_INFO_REQUIRED_SIZE < sizeof(NovaExtensionInitInfo));
static_assert(sizeof(NovaExtensionInitInfo) < sizeof(NovaExtensionInitInfoV1_1));
static_assert(sizeof(NovaExtensionInitInfoV1_1) < sizeof(NovaExtensionInitInfoV1_2));
static_assert(NOVA_EXT_INIT_INFO_V1_1_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfoV1_1));
static_assert(NOVA_EXT_INIT_INFO_V1_2_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfoV1_2));
static_assert(alignof(NovaExtensionInitInfo) <= alignof(NovaExtensionInitInfoV1_1));
static_assert(alignof(NovaExtensionInitInfoV1_1) <= alignof(NovaExtensionInitInfoV1_2));

static_assert(offsetof(NovaLanguageTableV1, struct_size) == offsetof(NovaLanguageTableV1_1, struct_size));
static_assert(offsetof(NovaLanguageTableV1, capabilities) == offsetof(NovaLanguageTableV1_1, capabilities));
static_assert(offsetof(NovaLanguageTableV1, restore) == offsetof(NovaLanguageTableV1_1, restore));
static_assert(offsetof(NovaLanguageTableV1_1, restore) == offsetof(NovaLanguageTableV1_2, restore));
static_assert(offsetof(NovaLanguageTableV1_1, hot_reload_protocol) ==
              offsetof(NovaLanguageTableV1_2, hot_reload_protocol));
static_assert(offsetof(NovaLanguageTableV1_1, on_hot_reload) == offsetof(NovaLanguageTableV1_2, on_hot_reload));
static_assert(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == sizeof(NovaLanguageTableV1));
static_assert(sizeof(NovaLanguageTableV1) < sizeof(NovaLanguageTableV1_1));
static_assert(sizeof(NovaLanguageTableV1_1) < sizeof(NovaLanguageTableV1_2));
static_assert(NOVA_LANGUAGE_TABLE_V1_1_REQUIRED_SIZE <= sizeof(NovaLanguageTableV1_1));
static_assert(NOVA_LANGUAGE_TABLE_V1_2_REQUIRED_SIZE <= sizeof(NovaLanguageTableV1_2));
static_assert(alignof(NovaLanguageTableV1) <= alignof(NovaLanguageTableV1_1));
static_assert(alignof(NovaLanguageTableV1_1) <= alignof(NovaLanguageTableV1_2));

/* Custom C-linkage test procs for missing-symbol, OOM, and misaligned-alloc rollback checks. */
extern "C" {

enum CustomProcBehavior : uint32_t {
    kAllocOom = 0u,
    kAllocOkNull = 1u,
    kAllocMisaligned = 2u,
};

struct CustomHostStub {
    const char* omit_symbol;
    uint32_t alloc_behavior;
    uint32_t alloc_calls;
    uint32_t free_calls;
    uint32_t report_calls;
    uint32_t register_calls;
    NovaLanguageTableV1_2 captured_table;
    alignas(16) uint8_t misaligned_backing[128];
};

static CustomHostStub g_custom_stub = {};

static int32_t CustomStubReportError(void* token, const char* utf8, uint32_t len, int32_t status) {
    (void)token;
    (void)utf8;
    (void)len;
    (void)status;
    if (g_custom_stub.report_calls < UINT32_MAX) {
        ++g_custom_stub.report_calls;
    }
    return NOVA_EXT_OK;
}

static int32_t CustomStubAlloc(void* token, uint32_t owner_domain, uint32_t size_bytes, uint32_t alignment,
                               void** out_ptr) {
    (void)token;
    (void)owner_domain;
    (void)size_bytes;
    (void)alignment;
    if (g_custom_stub.alloc_calls < UINT32_MAX) {
        ++g_custom_stub.alloc_calls;
    }
    if (out_ptr == nullptr) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (g_custom_stub.alloc_behavior == kAllocOom) {
        *out_ptr = nullptr;
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (g_custom_stub.alloc_behavior == kAllocOkNull) {
        *out_ptr = nullptr;
        return NOVA_EXT_OK;
    }
    *out_ptr = &g_custom_stub.misaligned_backing[1];
    return NOVA_EXT_OK;
}

static int32_t CustomStubFree(void* token, uint32_t caller_domain, void* ptr) {
    (void)token;
    (void)caller_domain;
    (void)ptr;
    if (g_custom_stub.free_calls < UINT32_MAX) {
        ++g_custom_stub.free_calls;
    }
    return NOVA_EXT_OK;
}

static int32_t CustomStubRegister(void* token, const NovaLanguageTableV1* table) {
    (void)token;
    if (g_custom_stub.register_calls < UINT32_MAX) {
        ++g_custom_stub.register_calls;
    }
    if (table == nullptr) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    uint32_t declared = 0u;
    memcpy(&declared, table, sizeof(declared));
    if (declared < NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    memset(&g_custom_stub.captured_table, 0, sizeof(g_custom_stub.captured_table));
    const size_t copy_size = NovaExt_ClampedPrefixSize(declared, sizeof(g_custom_stub.captured_table));
    memcpy(&g_custom_stub.captured_table, table, copy_size);
    return NOVA_EXT_OK;
}

static NovaProcFn CustomStubGetProc(const char* proc_name) {
    if (proc_name == nullptr) {
        return nullptr;
    }
    if (g_custom_stub.omit_symbol != nullptr && strcmp(proc_name, g_custom_stub.omit_symbol) == 0) {
        return nullptr;
    }
    if (strcmp(proc_name, "nova_report_error_v1") == 0) {
        return reinterpret_cast<NovaProcFn>(&CustomStubReportError);
    }
    if (strcmp(proc_name, "nova_language_register_v1") == 0) {
        return reinterpret_cast<NovaProcFn>(&CustomStubRegister);
    }
    if (strcmp(proc_name, "nova_alloc_v1") == 0) {
        return reinterpret_cast<NovaProcFn>(&CustomStubAlloc);
    }
    if (strcmp(proc_name, "nova_free_v1") == 0) {
        return reinterpret_cast<NovaProcFn>(&CustomStubFree);
    }
    return nullptr;
}

} // extern "C"

namespace {

inline void SafeInc(uint64_t& counter) noexcept {
    if (counter < UINT64_MAX) {
        ++counter;
    }
}

inline bool CheckedAddI64(int64_t left, int64_t right, int64_t& out) noexcept {
    if ((right > 0 && left > INT64_MAX - right) || (right < 0 && left < INT64_MIN - right)) {
        return false;
    }
    out = left + right;
    return true;
}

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

    void Check(bool condition, const char* expr, const char* file, int line) noexcept {
        SafeInc(checks);
        SafeInc(caseChecks);
        if (!condition) {
            SafeInc(failures);
            SafeInc(caseFailures);
            printf("FAIL %s: %s (%s:%d)\n", currentCase, expr, file, line);
        }
    }

    void EndCase() noexcept {
        SafeInc(cases);
        if (caseFailures != 0) {
            SafeInc(failedCases);
        }
        printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL", currentCase,
               static_cast<unsigned long long>(caseChecks));
    }
};

void RunCase(TestContext& ctx, const char* name, void (*fn)(TestContext&)) {
    ctx.BeginCase(name);
    fn(ctx);
    ctx.EndCase();
}

NovaValue MakeInt(int64_t v) noexcept {
    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = NOVA_VALUE_KIND_INT64;
    out.int_value = v;
    return out;
}

bool TailBytesAreZero(const void* ptr, size_t prefixBytes, size_t totalBytes) noexcept {
    if (ptr == nullptr || prefixBytes > totalBytes) {
        return false;
    }
    const uint8_t* bytes = static_cast<const uint8_t*>(ptr);
    for (size_t i = prefixBytes; i < totalBytes; ++i) {
        if (bytes[i] != 0u) {
            return false;
        }
    }
    return true;
}

void WriteU32Le(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void WriteU64Le(uint8_t* dst, uint64_t v) noexcept {
    for (uint32_t i = 0u; i < 8u; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
    }
}

void ExerciseV10Lifecycle(TestContext& ctx, const NovaLanguageTableV1* table, int64_t initialScore) {
    NOVA_COMPAT_CHECK(ctx, table != nullptr);
    if (table == nullptr) {
        return;
    }
    void* inst = table->create(table->user_data);
    NOVA_COMPAT_CHECK(ctx, inst != nullptr);
    if (inst == nullptr) {
        return;
    }
    NovaValue val;
    memset(&val, 0, sizeof(val));
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "score", 5u, &val) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, val.kind == NOVA_VALUE_KIND_INT64 && val.int_value == initialScore);

    int64_t expectedAdded = 0;
    NOVA_COMPAT_CHECK(ctx, CheckedAddI64(initialScore, 25, expectedAdded));
    NovaValue delta = MakeInt(25);
    NovaValue result;
    memset(&result, 0, sizeof(result));
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, &delta, 1u, &result) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == expectedAdded);

    uint8_t snap[128] = {};
    uint32_t written = 0u;
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, snap, sizeof(snap), &written) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, written > 0u && written <= sizeof(snap));

    NovaValue overrideScore = MakeInt(999);
    NOVA_COMPAT_CHECK(ctx, table->set(inst, table->user_data, "score", 5u, &overrideScore) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                               val.int_value == 999);

    NOVA_COMPAT_CHECK(ctx, table->restore(inst, table->user_data, snap, written) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                               val.int_value == expectedAdded);

    table->destroy(inst, table->user_data);
}

void ExerciseHardenedPluginBoundaries(TestContext& ctx, const NovaLanguageTableV1* table, uint32_t expectedSnapSize) {
    NOVA_COMPAT_CHECK(ctx, table != nullptr);
    if (table == nullptr) {
        return;
    }
    void* inst = table->create(table->user_data);
    NOVA_COMPAT_CHECK(ctx, inst != nullptr);
    if (inst == nullptr) {
        return;
    }

    /* Call/get/set invalid argument and unknown-member boundary checks. */
    NovaValue arg = MakeInt(5);
    NovaValue out{};
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "unknown_fn", 10u, &arg, 1u, &out) ==
                               NOVA_EXT_ERR_NOT_FOUND);
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "", 0u, &arg, 1u, &out) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, nullptr, 1u, &out) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, &arg, 1u, nullptr) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NovaValue corruptArg = MakeInt(1);
    corruptArg.reserved = 0xDEADBEEFu;
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, &corruptArg, 1u, &out) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "no_such_prop", 12u, &out) == NOVA_EXT_ERR_NOT_FOUND);
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "", 0u, &out) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "score", 5u, nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->set(inst, table->user_data, "no_such_prop", 12u, &arg) == NOVA_EXT_ERR_NOT_FOUND);
    NOVA_COMPAT_CHECK(ctx, table->set(inst, table->user_data, "score", 5u, &corruptArg) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NovaValue nilVal{};
    nilVal.kind = NOVA_VALUE_KIND_NIL;
    NOVA_COMPAT_CHECK(ctx, table->set(inst, table->user_data, "score", 5u, &nilVal) == NOVA_EXT_ERR_INVALID_ARGUMENT);

    /* Snapshot size-query and error boundaries. */
    uint32_t needed = 0u;
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, nullptr, 0u, nullptr) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, nullptr, 16u, &needed) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, nullptr, 0u, &needed) ==
                               NOVA_EXT_ERR_BUFFER_TOO_SMALL &&
                               needed == expectedSnapSize);
    uint8_t snap[64] = {};
    uint32_t written = 0u;
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, snap, expectedSnapSize - 1u, &written) ==
                               NOVA_EXT_ERR_BUFFER_TOO_SMALL &&
                               written == expectedSnapSize);
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, snap, expectedSnapSize, &written) == NOVA_EXT_OK &&
                               written == expectedSnapSize);

    /* Restore corrupt-magic, truncated, oversized, and null checks. */
    NOVA_COMPAT_CHECK(ctx, table->restore(inst, table->user_data, nullptr, expectedSnapSize) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->restore(inst, table->user_data, snap, expectedSnapSize - 1u) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->restore(inst, table->user_data, snap, expectedSnapSize + 1u) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    uint8_t badMagic[64] = {};
    memcpy(badMagic, snap, expectedSnapSize);
    badMagic[0] ^= 0xFFu;
    NOVA_COMPAT_CHECK(ctx, table->restore(inst, table->user_data, badMagic, expectedSnapSize) ==
                               NOVA_EXT_ERR_INVALID_STATE);

    /* Misaligned callback pointers must be cleanly rejected with zero UBSan traps. */
    alignas(16) uint8_t rawMisaligned[128] = {};
    NovaValue* badValPtr = reinterpret_cast<NovaValue*>(rawMisaligned + 1);
    uint32_t* badU32Ptr = reinterpret_cast<uint32_t*>(rawMisaligned + 1);
    NOVA_COMPAT_CHECK(ctx, table->create(rawMisaligned + 1) == nullptr);
    NOVA_COMPAT_CHECK(ctx, table->call(rawMisaligned + 1, table->user_data, "add_score", 9u, &arg, 1u, &out) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, badValPtr, 1u, &out) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, &arg, 1u, badValPtr) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->get(inst, table->user_data, "score", 5u, badValPtr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->set(inst, table->user_data, "score", 5u, badValPtr) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, table->snapshot(inst, table->user_data, snap, expectedSnapSize, badU32Ptr) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    table->destroy(rawMisaligned + 1, table->user_data);

    /* Normal destroy must clean up and tolerate no further leaks. */
    table->destroy(inst, table->user_data);
}

/* ---- Case 1: Prefix offsetof & byte-size freeze (v1.0/v1.1/v1.2) -------- */
void Case01LayoutFreezeC99AndCpp20(TestContext& ctx) {
    NovaAbiLayoutReport report;
    NOVA_COMPAT_CHECK(ctx, nova_abi_compat_verify_c99_layout(&report) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, report.checks_passed == 6u);
    NOVA_COMPAT_CHECK(ctx, report.pointer_size == sizeof(void*));
    NOVA_COMPAT_CHECK(ctx, report.init_required == NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
    NOVA_COMPAT_CHECK(ctx, report.init_v10_size == sizeof(NovaExtensionInitInfo));
    NOVA_COMPAT_CHECK(ctx, report.init_v11_size == sizeof(NovaExtensionInitInfoV1_1));
    NOVA_COMPAT_CHECK(ctx, report.init_v12_size == sizeof(NovaExtensionInitInfoV1_2));
    NOVA_COMPAT_CHECK(ctx, report.table_required == NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE);
    NOVA_COMPAT_CHECK(ctx, report.table_v10_size == sizeof(NovaLanguageTableV1));
    NOVA_COMPAT_CHECK(ctx, report.table_v11_size == sizeof(NovaLanguageTableV1_1));
    NOVA_COMPAT_CHECK(ctx, report.table_v12_size == sizeof(NovaLanguageTableV1_2));
    NOVA_COMPAT_CHECK(ctx, report.init_required < report.init_v10_size &&
                               report.init_v10_size < report.init_v11_size &&
                               report.init_v11_size < report.init_v12_size);
    NOVA_COMPAT_CHECK(ctx, report.table_required == report.table_v10_size &&
                               report.table_v10_size < report.table_v11_size &&
                               report.table_v11_size < report.table_v12_size);

    /* Overflow-safe counter saturation and TailBytesAreZero bounds checks. */
    uint64_t satCounter = UINT64_MAX;
    SafeInc(satCounter);
    NOVA_COMPAT_CHECK(ctx, satCounter == UINT64_MAX);
    int64_t ovfOut = 0;
    NOVA_COMPAT_CHECK(ctx, !CheckedAddI64(INT64_MAX, 1, ovfOut));
    NOVA_COMPAT_CHECK(ctx, !CheckedAddI64(INT64_MIN, -1, ovfOut));
    NOVA_COMPAT_CHECK(ctx, !TailBytesAreZero(nullptr, 0u, 8u));
    NOVA_COMPAT_CHECK(ctx, !TailBytesAreZero(&report, 16u, 8u));

    printf("ABI_COMPAT_LAYOUT ptr=%u init_req=%u init_v10=%u init_v11=%u init_v12=%u "
           "table_req=%u table_v10=%u table_v11=%u table_v12=%u\n",
           static_cast<unsigned>(report.pointer_size), static_cast<unsigned>(report.init_required),
           static_cast<unsigned>(report.init_v10_size), static_cast<unsigned>(report.init_v11_size),
           static_cast<unsigned>(report.init_v12_size), static_cast<unsigned>(report.table_required),
           static_cast<unsigned>(report.table_v10_size), static_cast<unsigned>(report.table_v11_size),
           static_cast<unsigned>(report.table_v12_size));
}

/* ---- Case 2: v1.1 & v1.2 hosts loading unmodified v1.0 C99 plugins ------ */
void Case02NewHostsLoadV10PluginsZeroOob(TestContext& ctx) {
    /* 2A: v1.1 host loading unmodified engine/extension/mock_c99_lang.c + heap-exact v1.0 plugin */
    {
        NovaCompatHostV1X host11;
        NovaCompatHostV1X_Init(&host11, NOVA_EXT_ABI_MINOR_V1_1);
        NovaCompatTokenV1X tok11;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host11, &tok11) == &tok11);
        NovaExtensionInitInfoV1_1 info11;
        NovaCompatHostV1X_FillInitInfoV1_1(&host11, &tok11, &info11);

        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host11, reinterpret_cast<const NovaExtensionInitInfo*>(&info11),
                                   &nova_mock_extension_entry) == NOVA_EXT_OK);
        const NovaLanguageTableV1_2* mockTbl =
                NovaCompatHostV1X_FindLanguage(&host11, NOVA_MOCK_LANGUAGE_NAME, 8u);
        NOVA_COMPAT_CHECK(ctx, mockTbl != nullptr);
        if (mockTbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, mockTbl->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, mockTbl->abi_major == 1u && mockTbl->abi_minor == 0u);
            NOVA_COMPAT_CHECK(ctx, mockTbl->hot_reload_protocol == 0u && mockTbl->reserved_v11 == 0u &&
                                       mockTbl->on_hot_reload == nullptr);
            NOVA_COMPAT_CHECK(ctx, mockTbl->memory_budget_bytes == 0u && mockTbl->memory_stats == nullptr);
            NOVA_COMPAT_CHECK(ctx, TailBytesAreZero(mockTbl, sizeof(NovaLanguageTableV1), sizeof(*mockTbl)));
            ExerciseV10Lifecycle(ctx, reinterpret_cast<const NovaLanguageTableV1*>(mockTbl), 0);
            NOVA_COMPAT_CHECK(ctx, host11.active_alloc_count == 0u && host11.active_alloc_bytes == 0u);
        }

        /* Heap-exact v1.0 table (ASan redzone immediately follows sizeof(NovaLanguageTableV1)) */
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host11, reinterpret_cast<const NovaExtensionInitInfo*>(&info11),
                                   &nova_v10_heap_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v10_heap_plugin_live_tables() == 0u);
        const NovaLanguageTableV1_2* heapTbl = NovaCompatHostV1X_FindLanguage(&host11, "c99-v10-heap", 12u);
        NOVA_COMPAT_CHECK(ctx, heapTbl != nullptr && host11.registered_count == 2u);
        if (heapTbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, heapTbl->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, heapTbl->abi_minor == 0u);
            NOVA_COMPAT_CHECK(ctx, TailBytesAreZero(heapTbl, sizeof(NovaLanguageTableV1), sizeof(*heapTbl)));
            ExerciseV10Lifecycle(ctx, reinterpret_cast<const NovaLanguageTableV1*>(heapTbl), 7);
            ExerciseHardenedPluginBoundaries(ctx, reinterpret_cast<const NovaLanguageTableV1*>(heapTbl), 20u);
            NOVA_COMPAT_CHECK(ctx, host11.active_alloc_count == 0u && host11.active_alloc_bytes == 0u);
        }

        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host11, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                   NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host11, "c99-v10-heap", 12u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, host11.registered_count == 0u && host11.active_alloc_count == 0u &&
                                   host11.active_alloc_bytes == 0u);
    }

    /* 2B: v1.2 host loading unmodified v1.0 plugins + heap-exact v1.1 plugin */
    {
        NovaCompatHostV1X host12;
        NovaCompatHostV1X_Init(&host12, NOVA_EXT_ABI_MINOR_V1_2);
        NovaCompatTokenV1X tok12;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host12, &tok12) == &tok12);
        NovaExtensionInitInfoV1_2 info12;
        NovaCompatHostV1X_FillInitInfoV1_2(&host12, &tok12, &info12);

        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&info12),
                                   &nova_mock_extension_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&info12),
                                   &nova_v10_heap_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v10_heap_plugin_live_tables() == 0u);

        const NovaLanguageTableV1_2* mockTbl =
                NovaCompatHostV1X_FindLanguage(&host12, NOVA_MOCK_LANGUAGE_NAME, 8u);
        const NovaLanguageTableV1_2* heapTbl = NovaCompatHostV1X_FindLanguage(&host12, "c99-v10-heap", 12u);
        NOVA_COMPAT_CHECK(ctx, mockTbl != nullptr && heapTbl != nullptr);
        if (mockTbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, mockTbl->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, TailBytesAreZero(mockTbl, sizeof(NovaLanguageTableV1), sizeof(*mockTbl)));
            ExerciseV10Lifecycle(ctx, reinterpret_cast<const NovaLanguageTableV1*>(mockTbl), 0);
        }
        if (heapTbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, heapTbl->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, TailBytesAreZero(heapTbl, sizeof(NovaLanguageTableV1), sizeof(*heapTbl)));
            ExerciseV10Lifecycle(ctx, reinterpret_cast<const NovaLanguageTableV1*>(heapTbl), 7);
        }

        /* v1.2 host also loads heap-exact v1.1 plugin: v1.1 tail intact, v1.2 tail zeroed! */
        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&info12),
                                   &nova_v11_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_live_tables() == 0u);
        const NovaLanguageTableV1_2* v11Tbl = NovaCompatHostV1X_FindLanguage(&host12, "c99-v11", 7u);
        NOVA_COMPAT_CHECK(ctx, v11Tbl != nullptr);
        if (v11Tbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, v11Tbl->struct_size == sizeof(NovaLanguageTableV1_1));
            NOVA_COMPAT_CHECK(ctx, v11Tbl->abi_minor == NOVA_EXT_ABI_MINOR_V1_1);
            NOVA_COMPAT_CHECK(ctx, v11Tbl->hot_reload_protocol == 11u && v11Tbl->on_hot_reload != nullptr);
            NOVA_COMPAT_CHECK(ctx, v11Tbl->memory_budget_bytes == 0u && v11Tbl->memory_stats == nullptr);
            NOVA_COMPAT_CHECK(ctx, TailBytesAreZero(v11Tbl, sizeof(NovaLanguageTableV1_1), sizeof(*v11Tbl)));
            ExerciseHardenedPluginBoundaries(ctx, reinterpret_cast<const NovaLanguageTableV1*>(v11Tbl), 12u);
            void* inst = v11Tbl->create(v11Tbl->user_data);
            NOVA_COMPAT_CHECK(ctx, inst != nullptr);
            if (inst != nullptr) {
                int64_t hrDelta = 0;
                NOVA_COMPAT_CHECK(ctx, v11Tbl->on_hot_reload(inst, v11Tbl->user_data, 3u, &hrDelta) == NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, hrDelta == 301);
                NOVA_COMPAT_CHECK(ctx, v11Tbl->on_hot_reload(inst, v11Tbl->user_data, 3u, nullptr) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                v11Tbl->destroy(inst, v11Tbl->user_data);
            }
        }

        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                   NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v10-heap", 12u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v11", 7u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, host12.registered_count == 0u && host12.active_alloc_count == 0u &&
                                   host12.active_alloc_bytes == 0u);
    }
}

/* ---- Case 3: v1.1/v1.2 plugins on v1.0/v1.1/v1.2 hosts (degradation) ---- */
void Case03NewPluginsOnOldHostsDegradeGracefully(TestContext& ctx) {
    /* 3A: Real engine/extension/nova_extension.c v1.0 host running v1.1 & v1.2 plugins */
    {
        NovaExtensionHost host10;
        NovaExtensionHost_Init(&host10);
        NovaExtensionToken tok10;
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_IssueToken(&host10, &tok10) == &tok10);
        NovaExtensionInitInfo info10;
        NovaExtensionHost_FillInitInfo(&host10, &tok10, &info10);

        /* v1.0 heap plugin overflow-checked arithmetic under UBSan */
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host10, &info10, &nova_v10_heap_plugin_entry) ==
                                   NOVA_EXT_OK);
        const NovaLanguageTableV1* v10On10 = NovaExtensionHost_FindLanguage(&host10, "c99-v10-heap", 12u);
        NOVA_COMPAT_CHECK(ctx, v10On10 != nullptr);
        if (v10On10 != nullptr) {
            void* inst = v10On10->create(v10On10->user_data);
            NOVA_COMPAT_CHECK(ctx, inst != nullptr);
            if (inst != nullptr) {
                NovaValue maxVal = MakeInt(INT64_MAX);
                NovaValue minVal = MakeInt(INT64_MIN);
                NovaValue plusOne = MakeInt(1);
                NovaValue minusOne = MakeInt(-1);
                NovaValue zeroVal = MakeInt(0);
                NovaValue out{};
                NOVA_COMPAT_CHECK(ctx, v10On10->set(inst, v10On10->user_data, "score", 5u, &maxVal) == NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, v10On10->call(inst, v10On10->user_data, "add_score", 9u, &plusOne, 1u, &out) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, v10On10->get(inst, v10On10->user_data, "score", 5u, &out) == NOVA_EXT_OK &&
                                           out.int_value == INT64_MAX);
                NOVA_COMPAT_CHECK(ctx, v10On10->set(inst, v10On10->user_data, "score", 5u, &minVal) == NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, v10On10->call(inst, v10On10->user_data, "add_score", 9u, &minusOne, 1u, &out) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, v10On10->get(inst, v10On10->user_data, "score", 5u, &out) == NOVA_EXT_OK &&
                                           out.int_value == INT64_MIN);

                /* Restore crafted snapshot with calls=INT64_MAX -> next add_score rejected with OUT_OF_CAPACITY. */
                uint8_t crafted[20] = {};
                WriteU32Le(crafted, UINT32_C(0x56313053));
                WriteU64Le(crafted + 4u, static_cast<uint64_t>(10));
                WriteU64Le(crafted + 12u, static_cast<uint64_t>(INT64_MAX));
                NOVA_COMPAT_CHECK(ctx, v10On10->restore(inst, v10On10->user_data, crafted, sizeof(crafted)) ==
                                           NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, v10On10->call(inst, v10On10->user_data, "add_score", 9u, &zeroVal, 1u, &out) ==
                                           NOVA_EXT_ERR_OUT_OF_CAPACITY);
                NOVA_COMPAT_CHECK(ctx, v10On10->get(inst, v10On10->user_data, "calls", 5u, &out) == NOVA_EXT_OK &&
                                           out.int_value == INT64_MAX);
                v10On10->destroy(inst, v10On10->user_data);
            }
        }
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host10, "c99-v10-heap", 12u) == NOVA_EXT_OK);

        /* v1.1 plugin degrades to v1.0 on real v1.0 host */
        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host10, &info10, &nova_v11_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_0);
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_telemetry_calls() == 0u);
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_live_tables() == 0u);
        const NovaLanguageTableV1* v11On10 = NovaExtensionHost_FindLanguage(&host10, "c99-v11", 7u);
        NOVA_COMPAT_CHECK(ctx, v11On10 != nullptr);
        if (v11On10 != nullptr) {
            NOVA_COMPAT_CHECK(ctx, v11On10->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, v11On10->abi_minor == 0u);
            NOVA_COMPAT_CHECK(ctx, (v11On10->capabilities & NOVA_LANG_CAP_V11_TELEMETRY) == 0u);
            ExerciseV10Lifecycle(ctx, v11On10, 11);
        }
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host10, "c99-v11", 7u) == NOVA_EXT_OK);

        /* v1.1 plugin submits oversized v1.1 table with abi_minor=0 -> tests fixed nova_extension.c clamping! */
        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE_OVERSIZED_TABLE);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host10, &info10, &nova_v11_plugin_entry) == NOVA_EXT_OK);
        v11On10 = NovaExtensionHost_FindLanguage(&host10, "c99-v11", 7u);
        NOVA_COMPAT_CHECK(ctx, v11On10 != nullptr);
        if (v11On10 != nullptr) {
            NOVA_COMPAT_CHECK(ctx, v11On10->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, v11On10->language_name_len == 7u &&
                                       memcmp(v11On10->language_name, "c99-v11", 7u) == 0);
            ExerciseV10Lifecycle(ctx, v11On10, 11);
        }
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host10, "c99-v11", 7u) == NOVA_EXT_OK);

        /* v1.2 plugin degrades to v1.0 (both exact v1.0 size and oversized v1.2 table clamp) */
        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host10, &info10, &nova_v12_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_0);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_telemetry_calls() == 0u && nova_v12_plugin_fence_calls() == 0u);
        const NovaLanguageTableV1* v12On10 = NovaExtensionHost_FindLanguage(&host10, "c99-v12", 7u);
        NOVA_COMPAT_CHECK(ctx, v12On10 != nullptr);
        if (v12On10 != nullptr) {
            NOVA_COMPAT_CHECK(ctx, v12On10->struct_size == sizeof(NovaLanguageTableV1));
            NOVA_COMPAT_CHECK(ctx, (v12On10->capabilities &
                                    (NOVA_LANG_CAP_V11_TELEMETRY | NOVA_LANG_CAP_V12_ASYNC_FENCE)) == 0u);
            ExerciseV10Lifecycle(ctx, v12On10, 12);
        }
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host10, "c99-v12", 7u) == NOVA_EXT_OK);

        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE_OVERSIZED_TABLE);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host10, &info10, &nova_v12_plugin_entry) == NOVA_EXT_OK);
        v12On10 = NovaExtensionHost_FindLanguage(&host10, "c99-v12", 7u);
        NOVA_COMPAT_CHECK(ctx, v12On10 != nullptr && v12On10->struct_size == sizeof(NovaLanguageTableV1));
        if (v12On10 != nullptr) {
            ExerciseV10Lifecycle(ctx, v12On10, 12);
        }
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host10, "c99-v12", 7u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, host10.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host10) == 0u &&
                                   NovaExtensionHost_ActiveAllocBytes(&host10) == 0u);
    }

    /* 3B: v1.2 plugin degrades to v1.1 on v1.1 host (v1.1 proc active, v1.2 proc absent) */
    {
        NovaCompatHostV1X host11;
        NovaCompatHostV1X_Init(&host11, NOVA_EXT_ABI_MINOR_V1_1);
        NovaCompatTokenV1X tok11;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host11, &tok11) == &tok11);
        NovaExtensionInitInfoV1_1 info11;
        NovaCompatHostV1X_FillInitInfoV1_1(&host11, &tok11, &info11);

        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host11, reinterpret_cast<const NovaExtensionInitInfo*>(&info11),
                                   &nova_v12_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_1);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_telemetry_calls() == 1u && nova_v12_plugin_fence_calls() == 0u);
        NOVA_COMPAT_CHECK(ctx, host11.telemetry_count == 1u && host11.telemetry_sum == 115 && host11.fence_count == 0u);
        const NovaLanguageTableV1_2* tbl = NovaCompatHostV1X_FindLanguage(&host11, "c99-v12", 7u);
        NOVA_COMPAT_CHECK(ctx, tbl != nullptr);
        if (tbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, tbl->struct_size == sizeof(NovaLanguageTableV1_1));
            NOVA_COMPAT_CHECK(ctx, (tbl->capabilities & NOVA_LANG_CAP_V11_TELEMETRY) != 0u);
            NOVA_COMPAT_CHECK(ctx, (tbl->capabilities & NOVA_LANG_CAP_V12_ASYNC_FENCE) == 0u);
            NOVA_COMPAT_CHECK(ctx, tbl->hot_reload_protocol == 12u && tbl->on_hot_reload != nullptr);
            NOVA_COMPAT_CHECK(ctx, tbl->memory_budget_bytes == 0u && tbl->memory_stats == nullptr);
            ExerciseV10Lifecycle(ctx, reinterpret_cast<const NovaLanguageTableV1*>(tbl), 12);
            NOVA_COMPAT_CHECK(ctx, host11.telemetry_count == 2u && host11.telemetry_sum == 140 &&
                                       host11.fence_count == 0u);
        }
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host11, "c99-v12", 7u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, host11.registered_count == 0u && host11.active_alloc_count == 0u);
    }

    /* 3C: v1.2 plugin running full v1.2 feature set on v1.2 host + UBSan overflow checks */
    {
        NovaCompatHostV1X host12;
        NovaCompatHostV1X_Init(&host12, NOVA_EXT_ABI_MINOR_V1_2);
        NovaCompatTokenV1X tok12;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host12, &tok12) == &tok12);
        NovaExtensionInitInfoV1_2 info12;
        NovaCompatHostV1X_FillInitInfoV1_2(&host12, &tok12, &info12);

        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&info12),
                                   &nova_v11_plugin_entry) == NOVA_EXT_OK);
        const NovaLanguageTableV1_2* tbl11 = NovaCompatHostV1X_FindLanguage(&host12, "c99-v11", 7u);
        NOVA_COMPAT_CHECK(ctx, tbl11 != nullptr);
        if (tbl11 != nullptr) {
            void* inst11 = tbl11->create(tbl11->user_data);
            NOVA_COMPAT_CHECK(ctx, inst11 != nullptr);
            if (inst11 != nullptr) {
                const uint32_t telBefore = host12.telemetry_count;
                NovaValue maxVal = MakeInt(INT64_MAX);
                NovaValue plusOne = MakeInt(1);
                NovaValue out{};
                NOVA_COMPAT_CHECK(ctx, tbl11->set(inst11, tbl11->user_data, "score", 5u, &maxVal) == NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, tbl11->call(inst11, tbl11->user_data, "add_score", 9u, &plusOne, 1u, &out) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, host12.telemetry_count == telBefore);
                tbl11->destroy(inst11, tbl11->user_data);
            }
        }
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v11", 7u) == NOVA_EXT_OK);

        /* Reset host12 counters for clean v1.2 checks. */
        NovaCompatHostV1X_Init(&host12, NOVA_EXT_ABI_MINOR_V1_2);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host12, &tok12) == &tok12);
        NovaCompatHostV1X_FillInitInfoV1_2(&host12, &tok12, &info12);

        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&info12),
                                   &nova_v12_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_2);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_telemetry_calls() == 1u && nova_v12_plugin_fence_calls() == 1u);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_last_fence_epoch() == 101u);
        NOVA_COMPAT_CHECK(ctx, host12.telemetry_count == 1u && host12.fence_count == 1u);
        const NovaLanguageTableV1_2* tbl = NovaCompatHostV1X_FindLanguage(&host12, "c99-v12", 7u);
        NOVA_COMPAT_CHECK(ctx, tbl != nullptr);
        if (tbl != nullptr) {
            NOVA_COMPAT_CHECK(ctx, tbl->struct_size == sizeof(NovaLanguageTableV1_2));
            NOVA_COMPAT_CHECK(ctx, (tbl->capabilities & NOVA_LANG_CAP_V11_TELEMETRY) != 0u);
            NOVA_COMPAT_CHECK(ctx, (tbl->capabilities & NOVA_LANG_CAP_V12_ASYNC_FENCE) != 0u);
            NOVA_COMPAT_CHECK(ctx, tbl->hot_reload_protocol == 12u && tbl->on_hot_reload != nullptr);
            NOVA_COMPAT_CHECK(ctx, tbl->memory_budget_bytes == 65536u && tbl->memory_stats != nullptr);
            ExerciseHardenedPluginBoundaries(ctx, reinterpret_cast<const NovaLanguageTableV1*>(tbl), 12u);
            void* inst = tbl->create(tbl->user_data);
            NOVA_COMPAT_CHECK(ctx, inst != nullptr);
            if (inst != nullptr) {
                NovaValue delta = MakeInt(8);
                NovaValue res;
                NOVA_COMPAT_CHECK(ctx, tbl->call(inst, tbl->user_data, "add_score", 9u, &delta, 1u, &res) ==
                                           NOVA_EXT_OK &&
                                           res.int_value == 20);
                NOVA_COMPAT_CHECK(ctx, host12.telemetry_count == 2u && host12.fence_count == 2u &&
                                           nova_v12_plugin_last_fence_epoch() == 102u);
                int64_t hrDelta = 0;
                uint64_t liveBytes = 0u;
                NOVA_COMPAT_CHECK(ctx, tbl->on_hot_reload(inst, tbl->user_data, 4u, &hrDelta) == NOVA_EXT_OK &&
                                           hrDelta == 820);
                NOVA_COMPAT_CHECK(ctx, tbl->memory_stats(inst, tbl->user_data, &liveBytes) == NOVA_EXT_OK &&
                                           liveBytes == 24u);

                /* Overflow-checked add_score and hot_reload_hook with score=INT64_MAX (zero UBSan UB). */
                NovaValue maxVal = MakeInt(INT64_MAX);
                NovaValue plusOne = MakeInt(1);
                NOVA_COMPAT_CHECK(ctx, tbl->set(inst, tbl->user_data, "score", 5u, &maxVal) == NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, tbl->call(inst, tbl->user_data, "add_score", 9u, &plusOne, 1u, &res) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, host12.telemetry_count == 2u && host12.fence_count == 2u);
                NOVA_COMPAT_CHECK(ctx, tbl->on_hot_reload(inst, tbl->user_data, 1u, &hrDelta) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, tbl->on_hot_reload(inst, tbl->user_data, 1u, nullptr) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, tbl->memory_stats(inst, tbl->user_data, nullptr) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                alignas(16) uint8_t misOut[32] = {};
                NOVA_COMPAT_CHECK(ctx, tbl->on_hot_reload(inst, tbl->user_data, 1u,
                                                          reinterpret_cast<int64_t*>(misOut + 1)) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                NOVA_COMPAT_CHECK(ctx, tbl->memory_stats(inst, tbl->user_data,
                                                         reinterpret_cast<uint64_t*>(misOut + 1)) ==
                                           NOVA_EXT_ERR_INVALID_ARGUMENT);
                tbl->destroy(inst, tbl->user_data);
            }
        }
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v12", 7u) == NOVA_EXT_OK);

        /* 3D: Forward compatibility against synthetic future v1.3 oversized init_info with unknown non-zero tail. */
        struct FutureInitV1_3 {
            NovaExtensionInitInfoV1_2 base;
            uint64_t future_field_a;
            uint64_t future_field_b;
        };
        FutureInitV1_3 futureInfo{};
        NovaCompatHostV1X_FillInitInfoV1_2(&host12, &tok12, &futureInfo.base);
        futureInfo.base.struct_size = static_cast<uint32_t>(sizeof(FutureInitV1_3));
        futureInfo.base.abi_minor = 3u;
        futureInfo.future_field_a = UINT64_C(0x5A5A5A5A5A5A5A5A);
        futureInfo.future_field_b = UINT64_C(0xA5A5A5A5A5A5A5A5);

        NOVA_COMPAT_CHECK(ctx, nova_v10_heap_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&futureInfo)) ==
                                   NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&futureInfo)) ==
                                   NOVA_EXT_OK &&
                               nova_v11_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_1);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&futureInfo)) ==
                                   NOVA_EXT_OK &&
                               nova_v12_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_2);
        NOVA_COMPAT_CHECK(ctx, nova_v10_heap_plugin_live_tables() == 0u && nova_v11_plugin_live_tables() == 0u &&
                                   nova_v12_plugin_live_tables() == 0u);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v10-heap", 12u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v11", 7u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v12", 7u) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, host12.registered_count == 0u && host12.active_alloc_count == 0u &&
                                   host12.active_alloc_bytes == 0u);
    }
}

/* ---- Case 4: Exact-size short init_info prefix on real v1.0 host -------- */
void Case04HeapExactShortInitPrefixOnRealHost(TestContext& ctx) {
    NovaExtensionHost host;
    NovaExtensionHost_Init(&host);
    NovaExtensionToken token;
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_IssueToken(&host, &token) == &token);

    NovaExtensionInitInfo full;
    NovaExtensionHost_FillInitInfo(&host, &token, &full);
    /* Allocate EXACT NOVA_EXT_INIT_INFO_REQUIRED_SIZE bytes on heap so ASan
     * catches any accidental read of host_features / reserved0 across ALL plugins! */
    void* shortInitBuf = malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
    NOVA_COMPAT_CHECK(ctx, shortInitBuf != nullptr);
    if (shortInitBuf != nullptr) {
        uint32_t reqSize = static_cast<uint32_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        memcpy(shortInitBuf, &full, NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        memcpy(shortInitBuf, &reqSize, sizeof(reqSize));
        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                   &host, static_cast<NovaExtensionInitInfo*>(shortInitBuf),
                                   &nova_mock_extension_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                   &host, static_cast<NovaExtensionInitInfo*>(shortInitBuf),
                                   &nova_v10_heap_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                   &host, static_cast<NovaExtensionInitInfo*>(shortInitBuf),
                                   &nova_v11_plugin_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                   &host, static_cast<NovaExtensionInitInfo*>(shortInitBuf),
                                   &nova_v12_plugin_entry) == NOVA_EXT_OK);
        free(shortInitBuf);
    }
    NOVA_COMPAT_CHECK(ctx, nova_v10_heap_plugin_live_tables() == 0u && nova_v11_plugin_live_tables() == 0u &&
                               nova_v12_plugin_live_tables() == 0u);
    NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_0 &&
                               nova_v12_plugin_negotiated_minor() == NOVA_EXT_ABI_MINOR_V1_0);
    NOVA_COMPAT_CHECK(ctx, host.registered_count == 4u);
    const NovaLanguageTableV1* mockTbl = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    const NovaLanguageTableV1* heapTbl = NovaExtensionHost_FindLanguage(&host, "c99-v10-heap", 12u);
    const NovaLanguageTableV1* v11Tbl = NovaExtensionHost_FindLanguage(&host, "c99-v11", 7u);
    const NovaLanguageTableV1* v12Tbl = NovaExtensionHost_FindLanguage(&host, "c99-v12", 7u);
    ExerciseV10Lifecycle(ctx, mockTbl, 0);
    ExerciseV10Lifecycle(ctx, heapTbl, 7);
    ExerciseV10Lifecycle(ctx, v11Tbl, 11);
    ExerciseV10Lifecycle(ctx, v12Tbl, 12);
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, "c99-v10-heap", 12u) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, "c99-v11", 7u) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, "c99-v12", 7u) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, host.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host) == 0u &&
                               NovaExtensionHost_ActiveAllocBytes(&host) == 0u);
}

/* Exercise the real C99 registration function with the v1.0 mock callbacks. */
void CheckRealTableContract(TestContext& ctx, NovaExtensionHost& host, NovaExtensionToken& token,
                            const NovaLanguageTableV1& baseline) {
    char name[] = {'c', 'o', 'p', 'y'};
    char ext[] = {'l', 'n', 'g'};
    struct {
        NovaLanguageTableV1 prefix;
        uint8_t unknownTail[32];
    } source = {baseline, {}};
    source.prefix.language_name = name;
    source.prefix.language_name_len = sizeof(name);
    source.prefix.extension = ext;
    source.prefix.extension_len = sizeof(ext);
    memset(source.unknownTail, 0xa5, sizeof(source.unknownTail));

    void* live = baseline.create(baseline.user_data);
    const uint32_t bytes = host.active_alloc_bytes;
    NOVA_COMPAT_CHECK(ctx, live != nullptr && bytes != 0u);
    const uint64_t order = host.next_registration_order;
    auto rejectMissing = [&](auto callback) {
        NovaLanguageTableV1 partial = source.prefix;
        partial.*callback = nullptr;
        NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(&token, &partial) == NOVA_EXT_ERR_INVALID_ARGUMENT);
        NOVA_COMPAT_CHECK(ctx, host.registered_count == 1u && host.next_registration_order == order);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_FindLanguage(&host, name, sizeof(name)) == nullptr);
    };
    rejectMissing(&NovaLanguageTableV1::create);
    rejectMissing(&NovaLanguageTableV1::destroy);
    rejectMissing(&NovaLanguageTableV1::call);
    rejectMissing(&NovaLanguageTableV1::get);
    rejectMissing(&NovaLanguageTableV1::set);
    rejectMissing(&NovaLanguageTableV1::snapshot);
    rejectMissing(&NovaLanguageTableV1::restore);
    NOVA_COMPAT_CHECK(ctx, host.active_alloc_count == 1u && host.active_alloc_bytes == bytes);
    if (live != nullptr) {
        const NovaValue delta = MakeInt(17);
        NovaValue result{};
        NOVA_COMPAT_CHECK(ctx, baseline.call(live, baseline.user_data, "add_score", 9u, &delta, 1u,
                                              &result) == NOVA_EXT_OK && result.int_value == 17);
        baseline.destroy(live, baseline.user_data);
    }

    ExerciseV10Lifecycle(ctx, &baseline, 0);
    NOVA_COMPAT_CHECK(ctx, host.active_alloc_count == 0u && host.active_alloc_bytes == 0u);

    source.prefix.struct_size = sizeof(source);
    NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(&token, &source.prefix) == NOVA_EXT_OK);
    memset(&source, 0, sizeof(source));
    memset(name, '?', sizeof(name));
    memset(ext, '?', sizeof(ext));
    const NovaLanguageTableV1* copy = NovaExtensionHost_FindLanguage(&host, "copy", 4u);
    NOVA_COMPAT_CHECK(ctx, copy != nullptr && host.registered_count == 2u);
    if (copy != nullptr) {
        NOVA_COMPAT_CHECK(ctx, copy->struct_size == sizeof(NovaLanguageTableV1));
        NOVA_COMPAT_CHECK(ctx, copy->language_name_len == 4u && memcmp(copy->language_name, "copy", 5u) == 0);
        NOVA_COMPAT_CHECK(ctx, copy->extension_len == 3u && memcmp(copy->extension, "lng", 4u) == 0);
        NOVA_COMPAT_CHECK(ctx, copy->user_data == baseline.user_data && copy->restore == baseline.restore);
        ExerciseV10Lifecycle(ctx, copy, 0);
    }
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, "copy", 4u) == NOVA_EXT_OK);
}

/* Direct negative, corrupt-size, alignment, missing-symbol, OOM, and rollback matrix for all 3 C99 plugins. */
void CheckDirectPluginHardeningMatrix(TestContext& ctx) {
    NovaCompatHostV1X host12;
    NovaCompatHostV1X_Init(&host12, NOVA_EXT_ABI_MINOR_V1_2);
    NovaCompatTokenV1X tok12;
    NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host12, &tok12) == &tok12);
    NovaExtensionInitInfoV1_2 valid12;
    NovaCompatHostV1X_FillInitInfoV1_2(&host12, &tok12, &valid12);

    const NovaExtensionEntryFn entries[3] = {
        &nova_v10_heap_plugin_entry,
        &nova_v11_plugin_entry,
        &nova_v12_plugin_entry,
    };

    nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
    nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);

    /* 1. Null, unaligned, corrupt struct_size (0, 3, 4, req-1), bad major (0, 2), null proc/token, non-zero reserved0. */
    for (size_t i = 0u; i < 3u; ++i) {
        NovaExtensionEntryFn entry = entries[i];
        NOVA_COMPAT_CHECK(ctx, entry(nullptr) == NOVA_EXT_ERR_INVALID_ARGUMENT);

        alignas(16) uint8_t unalignedBuf[sizeof(NovaExtensionInitInfoV1_2) + 8u] = {};
        memcpy(unalignedBuf + 1u, &valid12, sizeof(valid12));
        NOVA_COMPAT_CHECK(ctx, entry(reinterpret_cast<const NovaExtensionInitInfo*>(unalignedBuf + 1u)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);

        const uint32_t badSizes[4] = {0u, 3u, 4u, static_cast<uint32_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE - 1u)};
        for (size_t s = 0u; s < 4u; ++s) {
            const size_t allocBytes = badSizes[s] < sizeof(uint32_t) ? sizeof(uint32_t) : static_cast<size_t>(badSizes[s]);
            void* shortBuf = malloc(allocBytes);
            NOVA_COMPAT_CHECK(ctx, shortBuf != nullptr);
            if (shortBuf != nullptr) {
                memset(shortBuf, 0, allocBytes);
                memcpy(shortBuf, &badSizes[s], sizeof(uint32_t));
                NOVA_COMPAT_CHECK(ctx, entry(static_cast<const NovaExtensionInitInfo*>(shortBuf)) ==
                                           NOVA_EXT_ERR_SHORT_STRUCT);
                free(shortBuf);
            }
        }

        NovaExtensionInitInfoV1_2 badMajor = valid12;
        badMajor.abi_major = 0u;
        NOVA_COMPAT_CHECK(ctx, entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badMajor)) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);
        badMajor.abi_major = 2u;
        NOVA_COMPAT_CHECK(ctx, entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badMajor)) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);

        NovaExtensionInitInfoV1_2 badField = valid12;
        badField.get_proc_address = nullptr;
        NOVA_COMPAT_CHECK(ctx, entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badField)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
        badField = valid12;
        badField.library_token = nullptr;
        NOVA_COMPAT_CHECK(ctx, entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badField)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
        badField = valid12;
        badField.reserved0 = 1u;
        NOVA_COMPAT_CHECK(ctx, entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badField)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    }

    /* 2. Minor-vs-size corrupt prefix & minor-specific reserved non-zero checks (heap-exact under ASan). */
    {
        void* v10Sized = malloc(sizeof(NovaExtensionInitInfo));
        void* v11Sized = malloc(sizeof(NovaExtensionInitInfoV1_1));
        NOVA_COMPAT_CHECK(ctx, v10Sized != nullptr && v11Sized != nullptr);
        if (v10Sized != nullptr && v11Sized != nullptr) {
            NovaExtensionInitInfo corruptV11 = {};
            memcpy(&corruptV11, &valid12, sizeof(corruptV11));
            corruptV11.struct_size = static_cast<uint32_t>(sizeof(NovaExtensionInitInfo));
            corruptV11.abi_minor = NOVA_EXT_ABI_MINOR_V1_1;
            memcpy(v10Sized, &corruptV11, sizeof(corruptV11));
            NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_entry(static_cast<const NovaExtensionInitInfo*>(v10Sized)) ==
                                       NOVA_EXT_ERR_SHORT_STRUCT);
            NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(static_cast<const NovaExtensionInitInfo*>(v10Sized)) ==
                                       NOVA_EXT_ERR_SHORT_STRUCT);

            NovaExtensionInitInfoV1_1 corruptV12 = {};
            memcpy(&corruptV12, &valid12, sizeof(corruptV12));
            corruptV12.struct_size = static_cast<uint32_t>(sizeof(NovaExtensionInitInfoV1_1));
            corruptV12.abi_minor = NOVA_EXT_ABI_MINOR_V1_2;
            memcpy(v11Sized, &corruptV12, sizeof(corruptV12));
            NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(static_cast<const NovaExtensionInitInfo*>(v11Sized)) ==
                                       NOVA_EXT_ERR_SHORT_STRUCT);
        }
        free(v10Sized);
        free(v11Sized);

        NovaExtensionInitInfoV1_2 badRes = valid12;
        badRes.reserved_v11 = 1u;
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badRes)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badRes)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
        badRes = valid12;
        badRes.reserved_v12_a = 1u;
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badRes)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
        badRes = valid12;
        badRes.reserved_v12_b = 1u;
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&badRes)) ==
                                   NOVA_EXT_ERR_INVALID_ARGUMENT);
    }

    /* 3. Invalid negotiation mode rejected cleanly. */
    nova_v11_plugin_set_mode(99u);
    nova_v12_plugin_set_mode(99u);
    NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&valid12)) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_entry(reinterpret_cast<const NovaExtensionInitInfo*>(&valid12)) ==
                               NOVA_EXT_ERR_INVALID_ARGUMENT);
    nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
    nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);

    /* 4. Missing required host procs (each of the 4 required v1.0 procs). */
    const char* requiredProcs[4] = {
        "nova_report_error_v1",
        "nova_language_register_v1",
        "nova_alloc_v1",
        "nova_free_v1",
    };
    uint32_t dummyToken = 1u;
    for (size_t p = 0u; p < 4u; ++p) {
        memset(&g_custom_stub, 0, sizeof(g_custom_stub));
        g_custom_stub.omit_symbol = requiredProcs[p];
        NovaExtensionInitInfo stubInfo{};
        stubInfo.struct_size = static_cast<uint32_t>(sizeof(stubInfo));
        stubInfo.abi_major = NOVA_EXT_ABI_MAJOR;
        stubInfo.abi_minor = NOVA_EXT_ABI_MINOR_V1_0;
        stubInfo.get_proc_address = &CustomStubGetProc;
        stubInfo.library_token = &dummyToken;
        for (size_t i = 0u; i < 3u; ++i) {
            NOVA_COMPAT_CHECK(ctx, entries[i](&stubInfo) == NOVA_EXT_ERR_MISSING_SYMBOL);
        }
    }

    /* 5. OOM, OK+nullptr, and misaligned host alloc rollback (verifies free_fn called on misalignment, 0 leak). */
    for (size_t i = 0u; i < 3u; ++i) {
        for (uint32_t mode = kAllocOom; mode <= kAllocMisaligned; ++mode) {
            memset(&g_custom_stub, 0, sizeof(g_custom_stub));
            g_custom_stub.alloc_behavior = mode;
            NovaExtensionInitInfo stubInfo{};
            stubInfo.struct_size = static_cast<uint32_t>(sizeof(stubInfo));
            stubInfo.abi_major = NOVA_EXT_ABI_MAJOR;
            stubInfo.abi_minor = NOVA_EXT_ABI_MINOR_V1_0;
            stubInfo.get_proc_address = &CustomStubGetProc;
            stubInfo.library_token = &dummyToken;
            NOVA_COMPAT_CHECK(ctx, entries[i](&stubInfo) == NOVA_EXT_OK);
            NOVA_COMPAT_CHECK(ctx, g_custom_stub.captured_table.create != nullptr);
            if (g_custom_stub.captured_table.create != nullptr) {
                void* inst = g_custom_stub.captured_table.create(g_custom_stub.captured_table.user_data);
                NOVA_COMPAT_CHECK(ctx, inst == nullptr);
                NOVA_COMPAT_CHECK(ctx, g_custom_stub.alloc_calls == 1u);
                const uint32_t expectedFrees = (mode == kAllocMisaligned) ? 1u : 0u;
                NOVA_COMPAT_CHECK(ctx, g_custom_stub.free_calls == expectedFrees);
            }
        }
    }

    /* 6. Duplicate registration failure rollback: active instance & host telemetry/fence stay untouched, 0 leaks. */
    NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                               &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&valid12),
                               &nova_v12_plugin_entry) == NOVA_EXT_OK);
    const uint32_t telAfterFirst = host12.telemetry_count;
    const uint32_t fenceAfterFirst = host12.fence_count;
    const NovaLanguageTableV1_2* activeV12 = NovaCompatHostV1X_FindLanguage(&host12, "c99-v12", 7u);
    NOVA_COMPAT_CHECK(ctx, activeV12 != nullptr);
    void* liveInst = activeV12 != nullptr ? activeV12->create(activeV12->user_data) : nullptr;
    NOVA_COMPAT_CHECK(ctx, liveInst != nullptr);
    NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                               &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&valid12),
                               &nova_v12_plugin_entry) == NOVA_EXT_ERR_ALREADY_EXISTS);
    NOVA_COMPAT_CHECK(ctx, host12.telemetry_count == telAfterFirst && host12.fence_count == fenceAfterFirst);
    NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_live_tables() == 0u);
    if (activeV12 != nullptr && liveInst != nullptr) {
        NovaValue out{};
        NOVA_COMPAT_CHECK(ctx, activeV12->get(liveInst, activeV12->user_data, "score", 5u, &out) == NOVA_EXT_OK &&
                                   out.int_value == 12);
        activeV12->destroy(liveInst, activeV12->user_data);
    }
    NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v12", 7u) == NOVA_EXT_OK);

    /* 7. Real host allocation-table exhaustion (OOM/capacity) & full 0-leak recovery. */
    NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                               &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&valid12),
                               &nova_v10_heap_plugin_entry) == NOVA_EXT_OK);
    const NovaLanguageTableV1_2* heapTbl = NovaCompatHostV1X_FindLanguage(&host12, "c99-v10-heap", 12u);
    NOVA_COMPAT_CHECK(ctx, heapTbl != nullptr);
    if (heapTbl != nullptr) {
        void* pool[NOVA_EXT_MAX_ALLOCATIONS] = {};
        uint32_t created = 0u;
        for (uint32_t i = 0u; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
            pool[i] = heapTbl->create(heapTbl->user_data);
            if (pool[i] != nullptr) {
                ++created;
            }
        }
        NOVA_COMPAT_CHECK(ctx, created == NOVA_EXT_MAX_ALLOCATIONS &&
                                   host12.active_alloc_count == NOVA_EXT_MAX_ALLOCATIONS);
        NOVA_COMPAT_CHECK(ctx, heapTbl->create(heapTbl->user_data) == nullptr);
        heapTbl->destroy(pool[0], heapTbl->user_data);
        pool[0] = heapTbl->create(heapTbl->user_data);
        NOVA_COMPAT_CHECK(ctx, pool[0] != nullptr);
        for (uint32_t i = 0u; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
            heapTbl->destroy(pool[i], heapTbl->user_data);
        }
    }
    NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_UnregisterLanguage(&host12, "c99-v10-heap", 12u) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, host12.registered_count == 0u && host12.active_alloc_count == 0u &&
                               host12.active_alloc_bytes == 0u);
    NOVA_COMPAT_CHECK(ctx, nova_v10_heap_plugin_live_tables() == 0u && nova_v11_plugin_live_tables() == 0u &&
                               nova_v12_plugin_live_tables() == 0u);
}

/* ---- Case 5: Negative & rejection matrix -------------------------------- */
void Case05NegativeRejectionMatrix(TestContext& ctx) {
    /* 5A: Real v1.0 host negative tests */
    {
        NovaExtensionHost host;
        NovaExtensionHost_Init(&host);
        NovaExtensionToken token;
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_IssueToken(&host, &token) == &token);
        NovaExtensionInitInfo info;
        NovaExtensionHost_FillInitInfo(&host, &token, &info);

        /* Register baseline v1.0 plugin so we verify rejections leave it intact. */
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, &nova_mock_extension_entry) == NOVA_EXT_OK);
        const NovaLanguageTableV1* baseline = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
        NOVA_COMPAT_CHECK(ctx, baseline != nullptr && host.registered_count == 1u);
        if (baseline == nullptr) {
            return;
        }
        void* oldInstance = baseline->create(baseline->user_data);
        const uint32_t oldBytes = NovaExtensionHost_ActiveAllocBytes(&host);
        NOVA_COMPAT_CHECK(ctx, oldInstance != nullptr && oldBytes > 0u);

        /* Major mismatch (abi_major != 1) on init_info (0 and 2) */
        NovaExtensionInitInfo badMajor2 = info;
        badMajor2.abi_major = 2u;
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &badMajor2, &nova_v10_heap_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);
        NovaExtensionInitInfo badMajor0 = info;
        badMajor0.abi_major = 0u;
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &badMajor0, &nova_v10_heap_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);
        NovaExtensionInitInfo ahead = info;
        ahead.abi_minor = NOVA_EXT_ABI_MINOR + 1u;
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &ahead, &nova_v10_heap_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);

        /* Major mismatch on language table directly */
        NovaLanguageTableV1 badTableMajor = *baseline;
        badTableMajor.language_name = "bad-major";
        badTableMajor.language_name_len = 9u;
        badTableMajor.abi_major = 2u;
        NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(&token, &badTableMajor) == NOVA_EXT_ERR_ABI_MISMATCH);
        badTableMajor.abi_major = 0u;
        NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(&token, &badTableMajor) == NOVA_EXT_ERR_ABI_MISMATCH);

        /* Truncated init_info prefix (< required) using heap-exact short buffers (ASan checked) */
        {
            uint32_t* tinyInit = static_cast<uint32_t*>(malloc(sizeof(uint32_t)));
            NOVA_COMPAT_CHECK(ctx, tinyInit != nullptr);
            if (tinyInit != nullptr) {
                *tinyInit = static_cast<uint32_t>(sizeof(uint32_t));
                NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                           &host, reinterpret_cast<NovaExtensionInitInfo*>(tinyInit),
                                           &nova_v10_heap_plugin_entry) == NOVA_EXT_ERR_SHORT_STRUCT);
                free(tinyInit);
            }
            for (size_t missing = 1u; missing <= 4u; ++missing) {
                size_t almostSize = NOVA_EXT_INIT_INFO_REQUIRED_SIZE - missing;
                void* almostInit = malloc(almostSize);
                NOVA_COMPAT_CHECK(ctx, almostInit != nullptr);
                if (almostInit != nullptr) {
                    uint32_t almostU32 = static_cast<uint32_t>(almostSize);
                    memcpy(almostInit, &info, almostSize);
                    memcpy(almostInit, &almostU32, sizeof(almostU32));
                    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                               &host, static_cast<NovaExtensionInitInfo*>(almostInit),
                                               &nova_v10_heap_plugin_entry) == NOVA_EXT_ERR_SHORT_STRUCT);
                    free(almostInit);
                }
            }
        }

        /* Truncated language table prefix (< required) using heap-exact short buffers (ASan checked) */
        {
            uint32_t* tinyTable = static_cast<uint32_t*>(malloc(sizeof(uint32_t)));
            NOVA_COMPAT_CHECK(ctx, tinyTable != nullptr);
            if (tinyTable != nullptr) {
                *tinyTable = static_cast<uint32_t>(sizeof(uint32_t));
                NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(
                                           &token, reinterpret_cast<const NovaLanguageTableV1*>(tinyTable)) ==
                                           NOVA_EXT_ERR_SHORT_STRUCT);
                free(tinyTable);
            }
            for (size_t missing = 1u; missing <= 4u; ++missing) {
                size_t almostTableSize = NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE - missing;
                void* almostTable = malloc(almostTableSize);
                NOVA_COMPAT_CHECK(ctx, almostTable != nullptr);
                if (almostTable != nullptr) {
                    uint32_t almostTableU32 = static_cast<uint32_t>(almostTableSize);
                    memcpy(almostTable, baseline, almostTableSize);
                    memcpy(almostTable, &almostTableU32, sizeof(almostTableU32));
                    NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(
                                               &token, static_cast<const NovaLanguageTableV1*>(almostTable)) ==
                                               NOVA_EXT_ERR_SHORT_STRUCT);
                }
                free(almostTable);
            }
        }

        /* Ahead minor without degradation: strict v1.1 and strict v1.2 on v1.0 host */
        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_STRICT_ENTRY);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, &nova_v11_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_Diagnostic(&host)[0] != '\0');

        nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_STRICT_TABLE_MINOR);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, &nova_v11_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);
        NOVA_COMPAT_CHECK(ctx, nova_v11_plugin_live_tables() == 0u);

        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_STRICT_ENTRY);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, &nova_v12_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);

        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_STRICT_TABLE_MINOR);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, &nova_v12_plugin_entry) ==
                                   NOVA_EXT_ERR_ABI_MISMATCH);
        NOVA_COMPAT_CHECK(ctx, nova_v12_plugin_live_tables() == 0u);

        /* Baseline language must still be untouched and sole registration. */
        NOVA_COMPAT_CHECK(ctx, host.registered_count == 1u &&
                                   NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == baseline);
        NOVA_COMPAT_CHECK(ctx, host.active_alloc_count == 1u && host.active_alloc_bytes == oldBytes);
        if (oldInstance != nullptr) {
            const NovaValue delta = MakeInt(17);
            NovaValue result = {};
            NOVA_COMPAT_CHECK(ctx, baseline->call(oldInstance, baseline->user_data, "add_score", 9u, &delta, 1u,
                                                  &result) == NOVA_EXT_OK);
            NOVA_COMPAT_CHECK(ctx, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == 17);
            baseline->destroy(oldInstance, baseline->user_data);
        }
        NOVA_COMPAT_CHECK(ctx, host.active_alloc_count == 0u && host.active_alloc_bytes == 0u);

        CheckRealTableContract(ctx, host, token, *baseline);

        /* Revoked token rejection across every host v1.0 proc & InvokeEntry */
        void* liveAlloc = nullptr;
        NOVA_COMPAT_CHECK(ctx, nova_alloc_v1(&token, 9u, 32u, 16u, &liveAlloc) == NOVA_EXT_OK && liveAlloc != nullptr);
        NOVA_COMPAT_CHECK(ctx, nova_free_v1(&token, 9u, liveAlloc) == NOVA_EXT_OK);
        NovaLanguageTableV1 deniedTable = *baseline;
        deniedTable.language_name = NOVA_MOCK_LANGUAGE_NAME;
        deniedTable.extension = NOVA_MOCK_EXTENSION_NAME;
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) ==
                                   NOVA_EXT_OK);
        uint32_t tracesBeforeRevoke = NovaExtensionHost_TraceCount(&host);
        NovaExtensionHost_RevokeToken(&host, &token);

        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(&host, &info, &nova_v10_heap_plugin_entry) ==
                                   NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_COMPAT_CHECK(ctx, nova_language_register_v1(&token, &deniedTable) == NOVA_EXT_ERR_INVALID_TOKEN);
        void* deniedAlloc = nullptr;
        NOVA_COMPAT_CHECK(ctx, nova_alloc_v1(&token, 9u, 16u, 8u, &deniedAlloc) == NOVA_EXT_ERR_INVALID_TOKEN &&
                                   deniedAlloc == nullptr);
        NOVA_COMPAT_CHECK(ctx, nova_free_v1(&token, 9u, liveAlloc) == NOVA_EXT_ERR_INVALID_TOKEN);
        NovaValue srcVal = MakeInt(42);
        NovaValue dstVal;
        memset(&dstVal, 0, sizeof(dstVal));
        NOVA_COMPAT_CHECK(ctx, nova_value_clone_v1(&token, &dstVal, &srcVal) == NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_COMPAT_CHECK(ctx, nova_value_release_v1(&token, &dstVal) == NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_COMPAT_CHECK(ctx, nova_report_error_v1(&token, "denied", 6u, NOVA_EXT_ERR_INVALID_STATE) ==
                                   NOVA_EXT_ERR_INVALID_TOKEN);
        nova_debug_trace_v1(&token, "ignored", 7u);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_TraceCount(&host) == tracesBeforeRevoke);
        NOVA_COMPAT_CHECK(ctx, host.registered_count == 0u && NovaExtensionHost_ActiveAllocCount(&host) == 0u);
    }

    /* 5B: v1.1 host rejects strict v1.2 plugin without degradation; v1.2 host rejects revoked token on v1.1/v1.2 procs */
    {
        NovaCompatHostV1X host11;
        NovaCompatHostV1X_Init(&host11, NOVA_EXT_ABI_MINOR_V1_1);
        NovaCompatTokenV1X tok11;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host11, &tok11) == &tok11);
        NovaExtensionInitInfoV1_1 info11;
        NovaCompatHostV1X_FillInitInfoV1_1(&host11, &tok11, &info11);

        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_STRICT_ENTRY);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host11, reinterpret_cast<const NovaExtensionInitInfo*>(&info11),
                                   &nova_v12_plugin_entry) == NOVA_EXT_ERR_ABI_MISMATCH);
        nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_STRICT_TABLE_MINOR);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host11, reinterpret_cast<const NovaExtensionInitInfo*>(&info11),
                                   &nova_v12_plugin_entry) == NOVA_EXT_ERR_ABI_MISMATCH);
        NOVA_COMPAT_CHECK(ctx, host11.registered_count == 0u);

        /* Truncated table on v1.1 host (4-byte heap buffer, ASan checked) */
        uint32_t* tiny = static_cast<uint32_t*>(malloc(sizeof(uint32_t)));
        NOVA_COMPAT_CHECK(ctx, tiny != nullptr);
        if (tiny != nullptr) {
            *tiny = 4u;
            NOVA_COMPAT_CHECK(ctx, nova_v1x_language_register_v1(
                                       &tok11, reinterpret_cast<const NovaLanguageTableV1*>(tiny)) ==
                                       NOVA_EXT_ERR_SHORT_STRUCT);
            free(tiny);
        }
    }

    {
        NovaCompatHostV1X host12;
        NovaCompatHostV1X_Init(&host12, NOVA_EXT_ABI_MINOR_V1_2);
        NovaCompatTokenV1X tok12;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host12, &tok12) == &tok12);
        NovaExtensionInitInfoV1_2 info12;
        NovaCompatHostV1X_FillInitInfoV1_2(&host12, &tok12, &info12);

        uint32_t epoch = 0u;
        NOVA_COMPAT_CHECK(ctx, nova_v1x_telemetry_mark_v1_1(&tok12, 1u, 5) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, nova_v1x_async_fence_v1_2(&tok12, 99u, &epoch) == NOVA_EXT_OK && epoch == 101u);

        NovaCompatHostV1X_RevokeToken(&host12, &tok12);
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_InvokeEntry(
                                   &host12, reinterpret_cast<const NovaExtensionInitInfo*>(&info12),
                                   &nova_v10_heap_plugin_entry) == NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_COMPAT_CHECK(ctx, nova_v1x_telemetry_mark_v1_1(&tok12, 1u, 5) == NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_COMPAT_CHECK(ctx, nova_v1x_async_fence_v1_2(&tok12, 100u, &epoch) == NOVA_EXT_ERR_INVALID_TOKEN);
        NOVA_COMPAT_CHECK(ctx, host12.telemetry_count == 1u && host12.fence_count == 1u && epoch == 101u);
    }

    /* 5C: Direct plugin hardening matrix (alignment, corrupt sizes, missing procs, OOM, rollback, 0 leaks). */
    CheckDirectPluginHardeningMatrix(ctx);

    /* Reset plugin modes to default degrade. */
    nova_v11_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
    nova_v12_plugin_set_mode(NOVA_COMPAT_MODE_DEGRADE);
}

} // namespace

int main() {
    TestContext ctx;
    printf("NOVA_ABI_COMPAT_TESTS start\n");
    RunCase(ctx, "ABI-COMPAT-01 prefix offsetof and byte-size freeze (v1.0/v1.1/v1.2)", Case01LayoutFreezeC99AndCpp20);
    RunCase(ctx, "ABI-COMPAT-02 v1.1/v1.2 hosts load unmodified v1.0 C99 plugins with 0 OOB and 0 leak",
            Case02NewHostsLoadV10PluginsZeroOob);
    RunCase(ctx, "ABI-COMPAT-03 v1.1/v1.2 plugins gracefully degrade on v1.0/v1.1 hosts via get_proc_address",
            Case03NewPluginsOnOldHostsDegradeGracefully);
    RunCase(ctx, "ABI-COMPAT-04 heap-exact short init_info prefix on real nova_extension.c host",
            Case04HeapExactShortInitPrefixOnRealHost);
    RunCase(ctx, "ABI-COMPAT-05 negative rejection matrix (major mismatch, truncated prefix, ahead minor, revoked token)",
            Case05NegativeRejectionMatrix);
    printf("NOVA_ABI_COMPAT_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    if (ctx.failures == 0) {
        printf("NOVA_ABI_COMPAT_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_ABI_COMPAT_TESTS FAIL\n");
    return 1;
}
