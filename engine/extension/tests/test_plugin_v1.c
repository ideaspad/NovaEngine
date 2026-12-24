/* Real compiled native dynamic plugin v1 (ISO C99, zero STL, ABI-decoupled). */
#include "nova_extension_api.h"
#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DYN_V1_LANGUAGE_NAME "dyn-plugin"
#define DYN_V1_EXTENSION_NAME "dyn"
#define DYN_V1_OWNER_DOMAIN 11u
#define DYN_V1_STATE_MAGIC UINT64_C(0x44594E504C554731)
#define DYN_SNAP_MAGIC UINT32_C(0x4E445031)
#define DYN_SNAP_VERSION_V1 1u
#define DYN_SNAP_HEADER_SIZE 28u
#define DYN_NAME_CAPACITY 32u

typedef struct DynV1Runtime {
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn trace_fn;
    uint32_t observed_abi_minor;
    uint32_t observed_host_features;
} DynV1Runtime;

typedef struct DynV1State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    uint32_t name_length;
    uint32_t reserved;
    char name[DYN_NAME_CAPACITY];
} DynV1State;

static DynV1Runtime g_v1_runtime;
static NovaLanguageTableV1 g_v1_table;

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
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static uint64_t read_u64le(const uint8_t* src) {
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static int name_eq(const char* a, uint32_t a_len, const char* b) {
    size_t b_len = strlen(b);
    return a != NULL && a_len == (uint32_t)b_len && memcmp(a, b, b_len) == 0;
}

static void* v1_create(void* user_data) {
    DynV1Runtime* rt = (DynV1Runtime*)user_data;
    void* mem = NULL;
    DynV1State* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->library_token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, DYN_V1_OWNER_DOMAIN, (uint32_t)sizeof(DynV1State), 8u, &mem) !=
            NOVA_EXT_OK ||
        mem == NULL) {
        return NULL;
    }
    st = (DynV1State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = DYN_V1_STATE_MAGIC;
    st->score = 0;
    st->counter = 0;
    st->name_length = 2u;
    memcpy(st->name, "v1", 2u);
    return st;
}

static void v1_destroy(void* instance, void* user_data) {
    DynV1Runtime* rt = (DynV1Runtime*)user_data;
    DynV1State* st = (DynV1State*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != DYN_V1_STATE_MAGIC) {
        return;
    }
    st->magic = 0u;
    (void)rt->free_fn(rt->library_token, DYN_V1_OWNER_DOMAIN, instance);
}

static int32_t v1_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    DynV1Runtime* rt = (DynV1Runtime*)user_data;
    DynV1State* st = (DynV1State*)instance;
    if (rt == NULL || st == NULL || st->magic != DYN_V1_STATE_MAGIC || method_name == NULL ||
        out_result == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_result, 0, sizeof(*out_result));
    if (name_eq(method_name, method_len, "add_score")) {
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score += args[0].int_value;
        st->counter += 1;
        if (rt->trace_fn != NULL) {
            rt->trace_fn(rt->library_token, "v1.add_score", 12u);
        }
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score;
        return NOVA_EXT_OK;
    }
    if (name_eq(method_name, method_len, "compute")) {
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score + args[0].int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(method_name, method_len, "plugin_version")) {
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = 1;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_get(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                      NovaValue* out_value) {
    DynV1Runtime* rt = (DynV1Runtime*)user_data;
    DynV1State* st = (DynV1State*)instance;
    if (rt == NULL || st == NULL || st->magic != DYN_V1_STATE_MAGIC || prop_name == NULL ||
        out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_value, 0, sizeof(*out_value));
    if (name_eq(prop_name, prop_len, "score")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->score;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "counter")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->counter;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "version")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = 1;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "abi_minor")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = (int64_t)rt->observed_abi_minor;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "host_features")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = (int64_t)rt->observed_host_features;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "name")) {
        out_value->kind = NOVA_VALUE_KIND_STRING;
        out_value->string_data = st->name;
        out_value->string_length = st->name_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_set(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                      const NovaValue* value) {
    DynV1State* st = (DynV1State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != DYN_V1_STATE_MAGIC || prop_name == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(prop_name, prop_len, "score") && value->kind == NOVA_VALUE_KIND_INT64) {
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "name") && value->kind == NOVA_VALUE_KIND_STRING) {
        if (value->string_length > DYN_NAME_CAPACITY ||
            (value->string_length > 0u && value->string_data == NULL)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        memset(st->name, 0, sizeof(st->name));
        if (value->string_length > 0u) {
            memcpy(st->name, value->string_data, value->string_length);
        }
        st->name_length = value->string_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                           uint32_t* out_written) {
    DynV1State* st = (DynV1State*)instance;
    uint32_t needed;
    (void)user_data;
    if (st == NULL || st->magic != DYN_V1_STATE_MAGIC || out_written == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    needed = DYN_SNAP_HEADER_SIZE + st->name_length;
    *out_written = needed;
    if (out_bytes == NULL || out_capacity < needed) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes + 0u, DYN_SNAP_MAGIC);
    write_u32le(out_bytes + 4u, DYN_SNAP_VERSION_V1);
    write_u64le(out_bytes + 8u, (uint64_t)st->score);
    write_u64le(out_bytes + 16u, (uint64_t)st->counter);
    write_u32le(out_bytes + 24u, st->name_length);
    if (st->name_length > 0u) {
        memcpy(out_bytes + DYN_SNAP_HEADER_SIZE, st->name, st->name_length);
    }
    return NOVA_EXT_OK;
}

static int32_t v1_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    DynV1State* st = (DynV1State*)instance;
    uint32_t magic;
    uint32_t version;
    uint32_t name_len;
    (void)user_data;
    if (st == NULL || st->magic != DYN_V1_STATE_MAGIC || bytes == NULL ||
        byte_count < DYN_SNAP_HEADER_SIZE) {
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    magic = read_u32le(bytes + 0u);
    version = read_u32le(bytes + 4u);
    name_len = read_u32le(bytes + 24u);
    if (magic != DYN_SNAP_MAGIC || version != DYN_SNAP_VERSION_V1 || name_len > DYN_NAME_CAPACITY ||
        byte_count != DYN_SNAP_HEADER_SIZE + name_len) {
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    st->score = (int64_t)read_u64le(bytes + 8u);
    st->counter = (int64_t)read_u64le(bytes + 16u);
    memset(st->name, 0, sizeof(st->name));
    if (name_len > 0u) {
        memcpy(st->name, bytes + DYN_SNAP_HEADER_SIZE, name_len);
    }
    st->name_length = name_len;
    return NOVA_EXT_OK;
}

static int32_t v1_entry_impl(const NovaExtensionInitInfo* init_info) {
    NovaLanguageRegisterFn register_fn;
    NovaProcFn raw_proc;
    if (init_info == NULL || init_info->get_proc_address == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (init_info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (init_info->abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    memset(&g_v1_runtime, 0, sizeof(g_v1_runtime));
    g_v1_runtime.library_token = init_info->library_token;
    g_v1_runtime.observed_abi_minor = init_info->abi_minor;
    if (init_info->struct_size >= (uint32_t)sizeof(NovaExtensionInitInfo)) {
        g_v1_runtime.observed_host_features = init_info->host_features;
    }

    raw_proc = init_info->get_proc_address("nova_language_register_v1");
    if (raw_proc == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memcpy(&register_fn, &raw_proc, sizeof(register_fn));

    raw_proc = init_info->get_proc_address("nova_alloc_v1");
    if (raw_proc == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memcpy(&g_v1_runtime.alloc_fn, &raw_proc, sizeof(g_v1_runtime.alloc_fn));

    raw_proc = init_info->get_proc_address("nova_free_v1");
    if (raw_proc == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memcpy(&g_v1_runtime.free_fn, &raw_proc, sizeof(g_v1_runtime.free_fn));

    raw_proc = init_info->get_proc_address("nova_report_error_v1");
    if (raw_proc != NULL) {
        memcpy(&g_v1_runtime.report_fn, &raw_proc, sizeof(g_v1_runtime.report_fn));
    }
    raw_proc = init_info->get_proc_address("nova_debug_trace_v1");
    if (raw_proc != NULL) {
        memcpy(&g_v1_runtime.trace_fn, &raw_proc, sizeof(g_v1_runtime.trace_fn));
    }

    memset(&g_v1_table, 0, sizeof(g_v1_table));
    g_v1_table.struct_size = (uint32_t)sizeof(g_v1_table);
    g_v1_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_v1_table.abi_minor = init_info->abi_minor;
    g_v1_table.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    g_v1_table.language_name = DYN_V1_LANGUAGE_NAME;
    g_v1_table.language_name_len = (uint32_t)(sizeof(DYN_V1_LANGUAGE_NAME) - 1u);
    g_v1_table.extension = DYN_V1_EXTENSION_NAME;
    g_v1_table.extension_len = (uint32_t)(sizeof(DYN_V1_EXTENSION_NAME) - 1u);
    g_v1_table.user_data = &g_v1_runtime;
    g_v1_table.create = v1_create;
    g_v1_table.destroy = v1_destroy;
    g_v1_table.call = v1_call;
    g_v1_table.get = v1_get;
    g_v1_table.set = v1_set;
    g_v1_table.snapshot = v1_snapshot;
    g_v1_table.restore = v1_restore;

    return register_fn(init_info->library_token, &g_v1_table);
}

NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info) {
    return v1_entry_impl(init_info);
}

NOVA_EXTENSION_EXPORT int32_t nova_plugin_custom_entry(const NovaExtensionInitInfo* init_info) {
    return v1_entry_impl(init_info);
}
