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

/* Cross-language C++20 compile-time layout freeze matching layout_freeze_c99.c. */
static_assert(offsetof(NovaExtensionInitInfo, struct_size) == offsetof(NovaExtensionInitInfoV1_1, struct_size));
static_assert(offsetof(NovaExtensionInitInfo, library_token) == offsetof(NovaExtensionInitInfoV1_1, library_token));
static_assert(offsetof(NovaExtensionInitInfo, reserved0) == offsetof(NovaExtensionInitInfoV1_1, reserved0));
static_assert(offsetof(NovaExtensionInitInfoV1_1, host_v11_flags) ==
              offsetof(NovaExtensionInitInfoV1_2, host_v11_flags));
static_assert(offsetof(NovaExtensionInitInfoV1_1, reserved_v11) == offsetof(NovaExtensionInitInfoV1_2, reserved_v11));
static_assert(sizeof(NovaExtensionInitInfo) < sizeof(NovaExtensionInitInfoV1_1));
static_assert(sizeof(NovaExtensionInitInfoV1_1) < sizeof(NovaExtensionInitInfoV1_2));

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

namespace {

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
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            printf("FAIL %s: %s (%s:%d)\n", currentCase, expr, file, line);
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

void RunCase(TestContext& ctx, const char* name, void (*fn)(TestContext&)) {
    ctx.BeginCase(name);
    fn(ctx);
    ctx.EndCase();
}

NovaValue MakeInt(int64_t v) {
    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = NOVA_VALUE_KIND_INT64;
    out.int_value = v;
    return out;
}

bool TailBytesAreZero(const void* ptr, size_t prefixBytes, size_t totalBytes) {
    const uint8_t* bytes = static_cast<const uint8_t*>(ptr);
    for (size_t i = prefixBytes; i < totalBytes; ++i) {
        if (bytes[i] != 0u) {
            return false;
        }
    }
    return true;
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

    NovaValue delta = MakeInt(25);
    NovaValue result;
    memset(&result, 0, sizeof(result));
    NOVA_COMPAT_CHECK(ctx, table->call(inst, table->user_data, "add_score", 9u, &delta, 1u, &result) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, result.kind == NOVA_VALUE_KIND_INT64 && result.int_value == initialScore + 25);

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
                               val.int_value == initialScore + 25);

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
            void* inst = v11Tbl->create(v11Tbl->user_data);
            NOVA_COMPAT_CHECK(ctx, inst != nullptr);
            if (inst != nullptr) {
                int64_t hrDelta = 0;
                NOVA_COMPAT_CHECK(ctx, v11Tbl->on_hot_reload(inst, v11Tbl->user_data, 3u, &hrDelta) == NOVA_EXT_OK);
                NOVA_COMPAT_CHECK(ctx, hrDelta == 301);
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

    /* 3C: v1.2 plugin running full v1.2 feature set on v1.2 host */
    {
        NovaCompatHostV1X host12;
        NovaCompatHostV1X_Init(&host12, NOVA_EXT_ABI_MINOR_V1_2);
        NovaCompatTokenV1X tok12;
        NOVA_COMPAT_CHECK(ctx, NovaCompatHostV1X_IssueToken(&host12, &tok12) == &tok12);
        NovaExtensionInitInfoV1_2 info12;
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
                tbl->destroy(inst, tbl->user_data);
            }
        }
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
     * catches any accidental read of host_features / reserved0! */
    void* shortInitBuf = malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
    NOVA_COMPAT_CHECK(ctx, shortInitBuf != nullptr);
    if (shortInitBuf != nullptr) {
        uint32_t reqSize = static_cast<uint32_t>(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        memcpy(shortInitBuf, &full, NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        memcpy(shortInitBuf, &reqSize, sizeof(reqSize));
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                   &host, static_cast<NovaExtensionInitInfo*>(shortInitBuf),
                                   &nova_mock_extension_entry) == NOVA_EXT_OK);
        NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_InvokeEntry(
                                   &host, static_cast<NovaExtensionInitInfo*>(shortInitBuf),
                                   &nova_v10_heap_plugin_entry) == NOVA_EXT_OK);
        free(shortInitBuf);
    }
    NOVA_COMPAT_CHECK(ctx, host.registered_count == 2u);
    const NovaLanguageTableV1* mockTbl = NovaExtensionHost_FindLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    const NovaLanguageTableV1* heapTbl = NovaExtensionHost_FindLanguage(&host, "c99-v10-heap", 12u);
    ExerciseV10Lifecycle(ctx, mockTbl, 0);
    ExerciseV10Lifecycle(ctx, heapTbl, 7);
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    NOVA_COMPAT_CHECK(ctx, NovaExtensionHost_UnregisterLanguage(&host, "c99-v10-heap", 12u) == NOVA_EXT_OK);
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
