/* Pure C99 v1.0 plugin compiled ONLY against engine/extension/nova_extension_api.h.
 * Allocates its NovaLanguageTableV1 via exact-size malloc(sizeof(NovaLanguageTableV1))
 * so any over-read by a v1.1/v1.2 host immediately trips ASan heap-buffer-overflow. */

#include "nova_extension_api.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define V10_HEAP_LANG_NAME "c99-v10-heap"
#define V10_HEAP_EXT_NAME "v10"
#define V10_HEAP_OWNER_DOMAIN 3u
#define V10_STATE_MAGIC UINT64_C(0x5631304845415031)
#define V10_SNAP_MAGIC UINT32_C(0x56313053)

typedef struct V10HeapRuntime {
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    uint32_t capabilities;
} V10HeapRuntime;

typedef struct V10HeapState {
    uint64_t magic;
    int64_t score;
    int64_t calls;
} V10HeapState;

static V10HeapRuntime g_v10_runtime;
static NovaLanguageTableV1* g_v10_heap_table = NULL;
static uint32_t g_v10_live_tables = 0u;

static int32_t str_eq(const char* ptr, uint32_t len, const char* literal) {
    size_t n = strlen(literal);
    if (ptr == NULL || len != (uint32_t)n) {
        return 0;
    }
    return memcmp(ptr, literal, n) == 0 ? 1 : 0;
}

static void write_u32le(uint8_t* dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void write_u64le(uint8_t* dst, uint64_t v) {
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        dst[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
    }
}

static uint32_t read_u32le(const uint8_t* src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint64_t read_u64le(const uint8_t* src) {
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static void* v10_create(void* user_data) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    void* mem = NULL;
    V10HeapState* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->library_token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, V10_HEAP_OWNER_DOMAIN, (uint32_t)sizeof(V10HeapState), 8u, &mem) !=
        NOVA_EXT_OK) {
        return NULL;
    }
    st = (V10HeapState*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V10_STATE_MAGIC;
    st->score = 7;
    st->calls = 0;
    return st;
}

static void v10_destroy(void* instance, void* user_data) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    V10HeapState* st = (V10HeapState*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != V10_STATE_MAGIC) {
        return;
    }
    st->magic = 0u;
    (void)rt->free_fn(rt->library_token, V10_HEAP_OWNER_DOMAIN, instance);
}

static int32_t v10_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                        const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    V10HeapState* st = (V10HeapState*)instance;
    if (rt == NULL || st == NULL || st->magic != V10_STATE_MAGIC || method_name == NULL || out_result == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (str_eq(method_name, method_len, "add_score") != 0) {
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score += args[0].int_value;
        st->calls += 1;
        memset(out_result, 0, sizeof(*out_result));
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v10_get(void* instance, void* user_data, const char* prop, uint32_t prop_len, NovaValue* out_value) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    V10HeapState* st = (V10HeapState*)instance;
    if (rt == NULL || st == NULL || st->magic != V10_STATE_MAGIC || prop == NULL || out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_value, 0, sizeof(*out_value));
    if (str_eq(prop, prop_len, "score") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->score;
        return NOVA_EXT_OK;
    }
    if (str_eq(prop, prop_len, "calls") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->calls;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v10_set(void* instance, void* user_data, const char* prop, uint32_t prop_len,
                       const NovaValue* value) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    V10HeapState* st = (V10HeapState*)instance;
    if (rt == NULL || st == NULL || st->magic != V10_STATE_MAGIC || prop == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (str_eq(prop, prop_len, "score") != 0 && value->kind == NOVA_VALUE_KIND_INT64) {
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_ARGUMENT;
}

static int32_t v10_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                            uint32_t* out_written) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    V10HeapState* st = (V10HeapState*)instance;
    if (rt == NULL || st == NULL || st->magic != V10_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_written != NULL) {
        *out_written = 20u;
    }
    if (out_bytes == NULL || out_capacity < 20u) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, V10_SNAP_MAGIC);
    write_u64le(out_bytes + 4u, (uint64_t)st->score);
    write_u64le(out_bytes + 12u, (uint64_t)st->calls);
    return NOVA_EXT_OK;
}

static int32_t v10_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V10HeapRuntime* rt = (V10HeapRuntime*)user_data;
    V10HeapState* st = (V10HeapState*)instance;
    if (rt == NULL || st == NULL || st->magic != V10_STATE_MAGIC || bytes == NULL || byte_count < 20u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (read_u32le(bytes) != V10_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    st->score = (int64_t)read_u64le(bytes + 4u);
    st->calls = (int64_t)read_u64le(bytes + 12u);
    return NOVA_EXT_OK;
}

void nova_v10_heap_plugin_release_table(void) {
    if (g_v10_heap_table != NULL) {
        free(g_v10_heap_table);
        g_v10_heap_table = NULL;
        if (g_v10_live_tables > 0u) {
            g_v10_live_tables -= 1u;
        }
    }
}

uint32_t nova_v10_heap_plugin_live_tables(void) {
    return g_v10_live_tables;
}

int32_t nova_v10_heap_plugin_entry(const NovaExtensionInitInfo* init_info) {
    NovaGetProcAddressFn get_proc;
    NovaLanguageRegisterFn register_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    NovaLanguageTableV1* table;
    int32_t status;

    if (init_info == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (init_info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (init_info->abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    get_proc = init_info->get_proc_address;
    if (get_proc == NULL || init_info->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    report_fn = (NovaReportErrorFn)get_proc("nova_report_error_v1");
    register_fn = (NovaLanguageRegisterFn)get_proc("nova_language_register_v1");
    alloc_fn = (NovaAllocFn)get_proc("nova_alloc_v1");
    free_fn = (NovaFreeFn)get_proc("nova_free_v1");
    if (report_fn == NULL || register_fn == NULL || alloc_fn == NULL || free_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    debug_fn = (NovaDebugTraceFn)get_proc("nova_debug_trace_v1");

    g_v10_runtime.library_token = init_info->library_token;
    g_v10_runtime.alloc_fn = alloc_fn;
    g_v10_runtime.free_fn = free_fn;
    g_v10_runtime.report_fn = report_fn;
    g_v10_runtime.debug_fn = debug_fn;
    g_v10_runtime.capabilities = NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        g_v10_runtime.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
        debug_fn(init_info->library_token, "v10-heap init", 13u);
    }

    nova_v10_heap_plugin_release_table();
    table = (NovaLanguageTableV1*)malloc(sizeof(NovaLanguageTableV1));
    if (table == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    g_v10_heap_table = table;
    g_v10_live_tables += 1u;

    memset(table, 0, sizeof(*table));
    table->struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table->abi_major = NOVA_EXT_ABI_MAJOR;
    table->abi_minor = NOVA_EXT_ABI_MINOR;
    table->capabilities = g_v10_runtime.capabilities;
    table->language_name = V10_HEAP_LANG_NAME;
    table->language_name_len = (uint32_t)(sizeof(V10_HEAP_LANG_NAME) - 1u);
    table->extension = V10_HEAP_EXT_NAME;
    table->extension_len = (uint32_t)(sizeof(V10_HEAP_EXT_NAME) - 1u);
    table->user_data = &g_v10_runtime;
    table->create = v10_create;
    table->destroy = v10_destroy;
    table->call = v10_call;
    table->get = v10_get;
    table->set = v10_set;
    table->snapshot = v10_snapshot;
    table->restore = v10_restore;

    status = register_fn(init_info->library_token, table);
    /* Immediately free the heap table after registration: the host must have
     * copied only min(table->struct_size, host_table_size) bytes and must not
     * retain pointers to our short-lived descriptor buffer. */
    nova_v10_heap_plugin_release_table();
    return status;
}
