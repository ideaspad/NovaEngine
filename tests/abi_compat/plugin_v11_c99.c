#include "abi_v1_versions.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define V11_LANG_NAME "c99-v11"
#define V11_EXT_NAME "v11"
#define V11_OWNER_DOMAIN 4u
#define V11_STATE_MAGIC UINT64_C(0x563131504C554731)
#define V11_SNAP_MAGIC UINT32_C(0x56313153)

typedef struct V11Runtime {
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    NovaTelemetryMarkV11Fn telemetry_fn;
    uint32_t negotiated_minor;
    uint32_t capabilities;
} V11Runtime;

typedef struct V11State {
    uint64_t magic;
    int64_t score;
    uint32_t hot_reload_count;
    uint32_t reserved;
} V11State;

static V11Runtime g_v11_rt;
static uint32_t g_v11_mode = NOVA_COMPAT_MODE_DEGRADE;
static void* g_v11_heap_table = NULL;
static uint32_t g_v11_live_tables = 0u;
static uint32_t g_v11_telemetry_calls = 0u;

static int32_t v11_str_eq(const char* ptr, uint32_t len, const char* lit) {
    size_t n = strlen(lit);
    if (ptr == NULL || len != (uint32_t)n) {
        return 0;
    }
    return memcmp(ptr, lit, n) == 0 ? 1 : 0;
}

static void* v11_create(void* user_data) {
    V11Runtime* rt = (V11Runtime*)user_data;
    void* mem = NULL;
    V11State* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->library_token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, V11_OWNER_DOMAIN, (uint32_t)sizeof(V11State), 8u, &mem) != NOVA_EXT_OK) {
        return NULL;
    }
    st = (V11State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V11_STATE_MAGIC;
    st->score = 11;
    return st;
}

static void v11_destroy(void* instance, void* user_data) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != V11_STATE_MAGIC) {
        return;
    }
    st->magic = 0u;
    (void)rt->free_fn(rt->library_token, V11_OWNER_DOMAIN, instance);
}

static int32_t v11_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                        const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    if (rt == NULL || st == NULL || st->magic != V11_STATE_MAGIC || method_name == NULL || out_result == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v11_str_eq(method_name, method_len, "add_score") != 0) {
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score += args[0].int_value;
        if (rt->telemetry_fn != NULL) {
            if (rt->telemetry_fn(rt->library_token, 11u, args[0].int_value) == NOVA_EXT_OK) {
                g_v11_telemetry_calls += 1u;
            }
        }
        memset(out_result, 0, sizeof(*out_result));
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v11_get(void* instance, void* user_data, const char* prop, uint32_t prop_len, NovaValue* out_value) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    if (rt == NULL || st == NULL || st->magic != V11_STATE_MAGIC || prop == NULL || out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_value, 0, sizeof(*out_value));
    if (v11_str_eq(prop, prop_len, "score") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->score;
        return NOVA_EXT_OK;
    }
    if (v11_str_eq(prop, prop_len, "minor") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = (int64_t)rt->negotiated_minor;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v11_set(void* instance, void* user_data, const char* prop, uint32_t prop_len,
                       const NovaValue* value) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    if (rt == NULL || st == NULL || st->magic != V11_STATE_MAGIC || prop == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v11_str_eq(prop, prop_len, "score") != 0 && value->kind == NOVA_VALUE_KIND_INT64) {
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_ARGUMENT;
}

static int32_t v11_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                            uint32_t* out_written) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    if (rt == NULL || st == NULL || st->magic != V11_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_written != NULL) {
        *out_written = 12u;
    }
    if (out_bytes == NULL || out_capacity < 12u) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    out_bytes[0] = (uint8_t)(V11_SNAP_MAGIC & 0xFFu);
    out_bytes[1] = (uint8_t)((V11_SNAP_MAGIC >> 8) & 0xFFu);
    out_bytes[2] = (uint8_t)((V11_SNAP_MAGIC >> 16) & 0xFFu);
    out_bytes[3] = (uint8_t)((V11_SNAP_MAGIC >> 24) & 0xFFu);
    memcpy(out_bytes + 4u, &st->score, sizeof(st->score));
    return NOVA_EXT_OK;
}

static int32_t v11_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    uint32_t magic;
    if (rt == NULL || st == NULL || st->magic != V11_STATE_MAGIC || bytes == NULL || byte_count < 12u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
    if (magic != V11_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    memcpy(&st->score, bytes + 4u, sizeof(st->score));
    return NOVA_EXT_OK;
}

static int32_t v11_hot_reload_hook(void* instance, void* user_data, uint32_t generation, int64_t* out_delta) {
    V11Runtime* rt = (V11Runtime*)user_data;
    V11State* st = (V11State*)instance;
    if (rt == NULL || st == NULL || st->magic != V11_STATE_MAGIC || out_delta == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    st->hot_reload_count += 1u;
    *out_delta = (int64_t)generation * 100 + (int64_t)st->hot_reload_count;
    return NOVA_EXT_OK;
}

void nova_v11_plugin_set_mode(uint32_t mode) {
    g_v11_mode = mode;
}

void nova_v11_plugin_release_table(void) {
    if (g_v11_heap_table != NULL) {
        free(g_v11_heap_table);
        g_v11_heap_table = NULL;
        if (g_v11_live_tables > 0u) {
            g_v11_live_tables -= 1u;
        }
    }
}

uint32_t nova_v11_plugin_live_tables(void) {
    return g_v11_live_tables;
}

uint32_t nova_v11_plugin_negotiated_minor(void) {
    return g_v11_rt.negotiated_minor;
}

uint32_t nova_v11_plugin_telemetry_calls(void) {
    return g_v11_telemetry_calls;
}

int32_t nova_v11_plugin_entry(const NovaExtensionInitInfo* init_info) {
    NovaGetProcAddressFn get_proc;
    NovaLanguageRegisterFn register_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    NovaTelemetryMarkV11Fn telemetry_fn;
    uint32_t host_minor;
    uint32_t table_minor;
    size_t table_alloc_size;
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
    telemetry_fn = (NovaTelemetryMarkV11Fn)get_proc("nova_telemetry_mark_v1_1");
    host_minor = init_info->abi_minor;

    if (g_v11_mode == NOVA_COMPAT_MODE_STRICT_ENTRY) {
        if (host_minor < NOVA_EXT_ABI_MINOR_V1_1 || telemetry_fn == NULL) {
            static const char msg[] = "c99-v11 requires host ABI >= 1.1 and nova_telemetry_mark_v1_1";
            (void)report_fn(init_info->library_token, msg, (uint32_t)(sizeof(msg) - 1u), NOVA_EXT_ERR_ABI_MISMATCH);
            return NOVA_EXT_ERR_ABI_MISMATCH;
        }
    }

    memset(&g_v11_rt, 0, sizeof(g_v11_rt));
    g_v11_telemetry_calls = 0u;
    g_v11_rt.library_token = init_info->library_token;
    g_v11_rt.alloc_fn = alloc_fn;
    g_v11_rt.free_fn = free_fn;
    g_v11_rt.report_fn = report_fn;
    g_v11_rt.debug_fn = debug_fn;
    g_v11_rt.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        g_v11_rt.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
        debug_fn(init_info->library_token, "c99-v11 init", 12u);
    }

    if (host_minor >= NOVA_EXT_ABI_MINOR_V1_1 && telemetry_fn != NULL) {
        g_v11_rt.telemetry_fn = telemetry_fn;
        g_v11_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_1;
        g_v11_rt.capabilities |= NOVA_LANG_CAP_V11_TELEMETRY;
        if (telemetry_fn(init_info->library_token, 1u, 110) == NOVA_EXT_OK) {
            g_v11_telemetry_calls += 1u;
        }
        table_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
    } else if (g_v11_mode == NOVA_COMPAT_MODE_STRICT_TABLE_MINOR) {
        /* Intentionally submit abi_minor=1 without downgrading so the v1.0 host
         * must reject it with NOVA_EXT_ERR_ABI_MISMATCH. */
        g_v11_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
    } else if (g_v11_mode == NOVA_COMPAT_MODE_DEGRADE_OVERSIZED_TABLE) {
        /* Downgrade abi_minor=0 while submitting a v1.1-sized table to exercise
         * host upper-bound clamping min(table->struct_size, sizeof(slot->table)). */
        g_v11_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
    } else {
        /* Graceful degradation to v1.0 prefix. */
        g_v11_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_alloc_size = sizeof(NovaLanguageTableV1);
    }

    nova_v11_plugin_release_table();
    g_v11_heap_table = malloc(table_alloc_size);
    if (g_v11_heap_table == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    g_v11_live_tables += 1u;
    memset(g_v11_heap_table, 0, table_alloc_size);

    {
        NovaLanguageTableV1* base = (NovaLanguageTableV1*)g_v11_heap_table;
        base->struct_size = (uint32_t)table_alloc_size;
        base->abi_major = NOVA_EXT_ABI_MAJOR;
        base->abi_minor = table_minor;
        base->capabilities = g_v11_rt.capabilities;
        base->language_name = V11_LANG_NAME;
        base->language_name_len = (uint32_t)(sizeof(V11_LANG_NAME) - 1u);
        base->extension = V11_EXT_NAME;
        base->extension_len = (uint32_t)(sizeof(V11_EXT_NAME) - 1u);
        base->user_data = &g_v11_rt;
        base->create = v11_create;
        base->destroy = v11_destroy;
        base->call = v11_call;
        base->get = v11_get;
        base->set = v11_set;
        base->snapshot = v11_snapshot;
        base->restore = v11_restore;
        if (table_alloc_size >= sizeof(NovaLanguageTableV1_1)) {
            NovaLanguageTableV1_1* ext11 = (NovaLanguageTableV1_1*)g_v11_heap_table;
            ext11->hot_reload_protocol = 11u;
            ext11->reserved_v11 = 0u;
            ext11->on_hot_reload = v11_hot_reload_hook;
        }
        status = register_fn(init_info->library_token, base);
    }

    nova_v11_plugin_release_table();
    return status;
}
