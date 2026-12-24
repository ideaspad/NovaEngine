/* Real compiled native dynamic plugin v2 (ISO C99, zero STL, ABI-decoupled).
 * Exports:
 *  - nova_extension_get_entry: live v2 upgrade plugin migrating v1 snapshots
 *  - nova_plugin_failing_restore_entry: v2 plugin whose restore fails (tests rollback)
 *  - nova_plugin_failing_entry: v2 plugin whose entry rejects init (tests rollback)
 */
#include "nova_extension_api.h"
#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DYN_V2_LANGUAGE_NAME "dyn-plugin"
#define DYN_V2_EXTENSION_NAME "dyn"
#define DYN_V2_OWNER_DOMAIN 12u
#define DYN_V2_STATE_MAGIC UINT64_C(0x44594E504C554732)
#define DYN_SNAP_MAGIC UINT32_C(0x4E445031)
#define DYN_SNAP_VERSION_V1 1u
#define DYN_SNAP_VERSION_V2 2u
#define DYN_SNAP_V1_HEADER_SIZE 28u
#define DYN_SNAP_V2_HEADER_SIZE 36u
#define DYN_NAME_CAPACITY 32u

typedef struct DynV2Runtime {
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn trace_fn;
    uint32_t observed_abi_minor;
    uint32_t observed_host_features;
    uint32_t fail_restore;
} DynV2Runtime;

typedef struct DynV2State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    int64_t bonus;
    int64_t migrated;
    uint32_t name_length;
    uint32_t reserved;
    char name[DYN_NAME_CAPACITY];
} DynV2State;

static DynV2Runtime g_v2_runtime;
static NovaLanguageTableV1 g_v2_table;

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

static void* v2_create(void* user_data) {
    DynV2Runtime* rt = (DynV2Runtime*)user_data;
    void* mem = NULL;
    DynV2State* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->library_token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, DYN_V2_OWNER_DOMAIN, (uint32_t)sizeof(DynV2State), 8u, &mem) !=
            NOVA_EXT_OK ||
        mem == NULL) {
        return NULL;
    }
    st = (DynV2State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = DYN_V2_STATE_MAGIC;
    st->score = 0;
    st->counter = 0;
    st->bonus = 100;
    st->migrated = 0;
    st->name_length = 2u;
    memcpy(st->name, "v2", 2u);
    return st;
}

static void v2_destroy(void* instance, void* user_data) {
    DynV2Runtime* rt = (DynV2Runtime*)user_data;
    DynV2State* st = (DynV2State*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != DYN_V2_STATE_MAGIC) {
        return;
    }
    st->magic = 0u;
    (void)rt->free_fn(rt->library_token, DYN_V2_OWNER_DOMAIN, instance);
}

static int32_t v2_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    DynV2Runtime* rt = (DynV2Runtime*)user_data;
    DynV2State* st = (DynV2State*)instance;
    if (rt == NULL || st == NULL || st->magic != DYN_V2_STATE_MAGIC || method_name == NULL ||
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
            rt->trace_fn(rt->library_token, "v2.add_score", 12u);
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
        out_result->int_value = st->score + st->bonus + args[0].int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(method_name, method_len, "plugin_version")) {
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = 2;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v2_get(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                      NovaValue* out_value) {
    DynV2Runtime* rt = (DynV2Runtime*)user_data;
    DynV2State* st = (DynV2State*)instance;
    if (rt == NULL || st == NULL || st->magic != DYN_V2_STATE_MAGIC || prop_name == NULL ||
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
    if (name_eq(prop_name, prop_len, "bonus")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->bonus;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "migrated")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->migrated;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "version")) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = 2;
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

static int32_t v2_set(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                      const NovaValue* value) {
    DynV2State* st = (DynV2State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != DYN_V2_STATE_MAGIC || prop_name == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(prop_name, prop_len, "score") && value->kind == NOVA_VALUE_KIND_INT64) {
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(prop_name, prop_len, "bonus") && value->kind == NOVA_VALUE_KIND_INT64) {
        st->bonus = value->int_value;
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

static int32_t v2_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                           uint32_t* out_written) {
    DynV2State* st = (DynV2State*)instance;
    uint32_t needed;
    (void)user_data;
    if (st == NULL || st->magic != DYN_V2_STATE_MAGIC || out_written == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    needed = DYN_SNAP_V2_HEADER_SIZE + st->name_length;
    *out_written = needed;
    if (out_bytes == NULL || out_capacity < needed) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes + 0u, DYN_SNAP_MAGIC);
    write_u32le(out_bytes + 4u, DYN_SNAP_VERSION_V2);
    write_u64le(out_bytes + 8u, (uint64_t)st->score);
    write_u64le(out_bytes + 16u, (uint64_t)st->counter);
    write_u64le(out_bytes + 24u, (uint64_t)st->bonus);
    write_u32le(out_bytes + 32u, st->name_length);
    if (st->name_length > 0u) {
        memcpy(out_bytes + DYN_SNAP_V2_HEADER_SIZE, st->name, st->name_length);
    }
    return NOVA_EXT_OK;
}

static int32_t v2_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    DynV2Runtime* rt = (DynV2Runtime*)user_data;
    DynV2State* st = (DynV2State*)instance;
    uint32_t magic;
    uint32_t version;
    if (rt == NULL || st == NULL || st->magic != DYN_V2_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (rt->fail_restore != 0u) {
        if (rt->report_fn != NULL) {
            (void)rt->report_fn(rt->library_token, "injected v2 dll restore failure", 31u,
                                NOVA_EXT_ERR_INVALID_ENCODING);
        }
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    if (bytes == NULL || byte_count < DYN_SNAP_V1_HEADER_SIZE) {
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    magic = read_u32le(bytes + 0u);
    version = read_u32le(bytes + 4u);
    if (magic != DYN_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    if (version == DYN_SNAP_VERSION_V1) {
        uint32_t name_len = read_u32le(bytes + 24u);
        if (name_len > DYN_NAME_CAPACITY || byte_count != DYN_SNAP_V1_HEADER_SIZE + name_len) {
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
        st->score = (int64_t)read_u64le(bytes + 8u);
        st->counter = (int64_t)read_u64le(bytes + 16u);
        st->bonus = 100;
        st->migrated = 1;
        memset(st->name, 0, sizeof(st->name));
        if (name_len > 0u) {
            memcpy(st->name, bytes + DYN_SNAP_V1_HEADER_SIZE, name_len);
        }
        st->name_length = name_len;
        return NOVA_EXT_OK;
    }
    if (version == DYN_SNAP_VERSION_V2 && byte_count >= DYN_SNAP_V2_HEADER_SIZE) {
        uint32_t name_len = read_u32le(bytes + 32u);
        if (name_len > DYN_NAME_CAPACITY || byte_count != DYN_SNAP_V2_HEADER_SIZE + name_len) {
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
        st->score = (int64_t)read_u64le(bytes + 8u);
        st->counter = (int64_t)read_u64le(bytes + 16u);
        st->bonus = (int64_t)read_u64le(bytes + 24u);
        st->migrated = 0;
        memset(st->name, 0, sizeof(st->name));
        if (name_len > 0u) {
            memcpy(st->name, bytes + DYN_SNAP_V2_HEADER_SIZE, name_len);
        }
        st->name_length = name_len;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_ENCODING;
}

static int32_t v2_entry_common(const NovaExtensionInitInfo* init_info, uint32_t fail_restore) {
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

    memset(&g_v2_runtime, 0, sizeof(g_v2_runtime));
    g_v2_runtime.library_token = init_info->library_token;
    g_v2_runtime.observed_abi_minor = init_info->abi_minor;
    g_v2_runtime.fail_restore = fail_restore;
    if (init_info->struct_size >= (uint32_t)sizeof(NovaExtensionInitInfo)) {
        g_v2_runtime.observed_host_features = init_info->host_features;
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
    memcpy(&g_v2_runtime.alloc_fn, &raw_proc, sizeof(g_v2_runtime.alloc_fn));

    raw_proc = init_info->get_proc_address("nova_free_v1");
    if (raw_proc == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memcpy(&g_v2_runtime.free_fn, &raw_proc, sizeof(g_v2_runtime.free_fn));

    raw_proc = init_info->get_proc_address("nova_report_error_v1");
    if (raw_proc != NULL) {
        memcpy(&g_v2_runtime.report_fn, &raw_proc, sizeof(g_v2_runtime.report_fn));
    }
    raw_proc = init_info->get_proc_address("nova_debug_trace_v1");
    if (raw_proc != NULL) {
        memcpy(&g_v2_runtime.trace_fn, &raw_proc, sizeof(g_v2_runtime.trace_fn));
    }

    if (fail_restore != 0u) {
        /* Allocate module-scoped scratch memory to prove rollback reclaims it. */
        void* scratch = NULL;
        if (g_v2_runtime.alloc_fn(init_info->library_token, DYN_V2_OWNER_DOMAIN, 64u, 8u, &scratch) !=
            NOVA_EXT_OK) {
            return NOVA_EXT_ERR_OUT_OF_MEMORY;
        }
    }

    memset(&g_v2_table, 0, sizeof(g_v2_table));
    g_v2_table.struct_size = (uint32_t)sizeof(g_v2_table);
    g_v2_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_v2_table.abi_minor = init_info->abi_minor;
    g_v2_table.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    g_v2_table.language_name = DYN_V2_LANGUAGE_NAME;
    g_v2_table.language_name_len = (uint32_t)(sizeof(DYN_V2_LANGUAGE_NAME) - 1u);
    g_v2_table.extension = DYN_V2_EXTENSION_NAME;
    g_v2_table.extension_len = (uint32_t)(sizeof(DYN_V2_EXTENSION_NAME) - 1u);
    g_v2_table.user_data = &g_v2_runtime;
    g_v2_table.create = v2_create;
    g_v2_table.destroy = v2_destroy;
    g_v2_table.call = v2_call;
    g_v2_table.get = v2_get;
    g_v2_table.set = v2_set;
    g_v2_table.snapshot = v2_snapshot;
    g_v2_table.restore = v2_restore;

    return register_fn(init_info->library_token, &g_v2_table);
}

NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info) {
    return v2_entry_common(init_info, 0u);
}

NOVA_EXTENSION_EXPORT int32_t nova_plugin_failing_restore_entry(const NovaExtensionInitInfo* init_info) {
    return v2_entry_common(init_info, 1u);
}

NOVA_EXTENSION_EXPORT int32_t nova_plugin_failing_entry(const NovaExtensionInitInfo* init_info) {
    NovaReportErrorFn report_fn = NULL;
    NovaProcFn raw_proc;
    if (init_info != NULL && init_info->get_proc_address != NULL) {
        raw_proc = init_info->get_proc_address("nova_report_error_v1");
        if (raw_proc != NULL) {
            memcpy(&report_fn, &raw_proc, sizeof(report_fn));
            (void)report_fn(init_info->library_token, "injected v2 dll entry failure", 29u,
                            NOVA_EXT_ERR_INVALID_STATE);
        }
    }
    return NOVA_EXT_ERR_INVALID_STATE;
}
