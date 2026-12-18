#include "sust03_plugins.h"
#include "engine_c_api.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define V1_STATE_MAGIC UINT64_C(0x5333563130303031)
#define V1_SNAP_MAGIC UINT32_C(0x3133534E) /* "NS31" */
#define V1_SNAP_VERSION 1u
#define V1_SNAP_HEADER_SIZE 28u
#define V1_NAME_CAPACITY 32u
#define V1_OWNER_DOMAIN 101u

typedef struct V1Runtime {
    void* token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn trace_fn;
} V1Runtime;

typedef struct V1State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    uint32_t name_len;
    uint32_t reserved;
    char name[V1_NAME_CAPACITY];
} V1State;

static V1Runtime g_v1_runtime;
static NovaLanguageTableV1 g_v1_table;
const NovaExtensionIdentity nova_sust03_v1_identity = NOVA_EXTENSION_GENERATED_IDENTITY;
NovaSust03Audit nova_sust03_v1_audit;

static void write_u32le(uint8_t* dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void write_u64le(uint8_t* dst, uint64_t v) {
    uint32_t i;
    for (i = 0; i < 8u; ++i) {
        dst[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
    }
}

static uint32_t read_u32le(const uint8_t* src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint64_t read_u64le(const uint8_t* src) {
    uint64_t v = 0;
    uint32_t i;
    for (i = 0; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static int name_eq(const char* a, uint32_t len, const char* b) {
    size_t blen = strlen(b);
    return (a != NULL && len == (uint32_t)blen && memcmp(a, b, blen) == 0) ? 1 : 0;
}

static void set_int(NovaValue* out, int64_t v) {
    memset(out, 0, sizeof(*out));
    out->kind = NOVA_VALUE_KIND_INT64;
    out->int_value = v;
}

static void* v1_create(void* user_data) {
    V1Runtime* rt = (V1Runtime*)user_data;
    void* mem = NULL;
    V1State* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->token, V1_OWNER_DOMAIN, (uint32_t)sizeof(V1State), 8u, &mem) != NOVA_EXT_OK || mem == NULL) {
        return NULL;
    }
    st = (V1State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V1_STATE_MAGIC;
    st->score = 0;
    st->counter = 0;
    st->name_len = 9u;
    memcpy(st->name, "sust03-v1", 9u);
    ++nova_sust03_v1_audit.created;
    return st;
}

static void v1_destroy(void* instance, void* user_data) {
    V1Runtime* rt = (V1Runtime*)user_data;
    V1State* st = (V1State*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != V1_STATE_MAGIC) {
        return;
    }
    st->magic = 0;
    if (rt->free_fn(rt->token, V1_OWNER_DOMAIN, instance) == NOVA_EXT_OK) {
        ++nova_sust03_v1_audit.freed;
    }
}

static int32_t v1_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V1State* st = (V1State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != V1_STATE_MAGIC || method_name == NULL || out_result == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(method_name, method_len, "add_score")) {
        int64_t next;
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (st->counter == INT64_MAX) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        next = (int64_t)((uint64_t)st->score + (uint64_t)args[0].int_value);
        st->score = next;
        st->counter += 1;
        set_int(out_result, next);
        return NOVA_EXT_OK;
    }
    if (name_eq(method_name, method_len, "get_score")) {
        if (arg_count != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        set_int(out_result, st->score);
        return NOVA_EXT_OK;
    }
    if (name_eq(method_name, method_len, "get_version")) {
        if (arg_count != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        set_int(out_result, 1);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      NovaValue* out_value) {
    V1State* st = (V1State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != V1_STATE_MAGIC || property_name == NULL || out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score")) {
        set_int(out_value, st->score);
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "counter")) {
        set_int(out_value, st->counter);
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "version")) {
        set_int(out_value, 1);
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "name")) {
        memset(out_value, 0, sizeof(*out_value));
        out_value->kind = NOVA_VALUE_KIND_STRING;
        out_value->string_data = st->name;
        out_value->string_length = st->name_len;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      const NovaValue* value) {
    V1State* st = (V1State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != V1_STATE_MAGIC || property_name == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score")) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "name")) {
        if (value->kind != NOVA_VALUE_KIND_STRING || value->string_length > V1_NAME_CAPACITY ||
            (value->string_length > 0u && value->string_data == NULL)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (value->string_length > 0u) {
            memmove(st->name, value->string_data, value->string_length);
        }
        if (value->string_length < V1_NAME_CAPACITY) {
            memset(st->name + value->string_length, 0, V1_NAME_CAPACITY - value->string_length);
        }
        st->name_len = value->string_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                           uint32_t* out_written) {
    V1State* st = (V1State*)instance;
    uint32_t needed;
    (void)user_data;
    if (st == NULL || st->magic != V1_STATE_MAGIC || (out_bytes == NULL && out_written == NULL)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    needed = V1_SNAP_HEADER_SIZE + st->name_len;
    if (out_written != NULL) {
        *out_written = needed;
    }
    if (out_bytes == NULL || out_capacity < needed) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, V1_SNAP_MAGIC);
    write_u32le(out_bytes + 4u, V1_SNAP_VERSION);
    write_u64le(out_bytes + 8u, (uint64_t)st->score);
    write_u64le(out_bytes + 16u, (uint64_t)st->counter);
    write_u32le(out_bytes + 24u, st->name_len);
    if (st->name_len > 0u) {
        memcpy(out_bytes + V1_SNAP_HEADER_SIZE, st->name, st->name_len);
    }
    return NOVA_EXT_OK;
}

static int32_t v1_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V1State* st = (V1State*)instance;
    uint32_t magic;
    uint32_t version;
    uint32_t nlen;
    (void)user_data;
    if (st == NULL || st->magic != V1_STATE_MAGIC || bytes == NULL || byte_count < V1_SNAP_HEADER_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = read_u32le(bytes);
    version = read_u32le(bytes + 4u);
    if (magic != V1_SNAP_MAGIC || version != V1_SNAP_VERSION) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    nlen = read_u32le(bytes + 24u);
    if (nlen > V1_NAME_CAPACITY || byte_count != V1_SNAP_HEADER_SIZE + nlen) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    st->score = (int64_t)read_u64le(bytes + 8u);
    st->counter = (int64_t)read_u64le(bytes + 16u);
    st->name_len = nlen;
    if (nlen > 0u) {
        memcpy(st->name, bytes + V1_SNAP_HEADER_SIZE, nlen);
    }
    ++nova_sust03_v1_audit.restored;
    return NOVA_EXT_OK;
}

int32_t nova_sust03_v1_entry(const NovaExtensionInitInfo* init_info) {
    NovaLanguageRegisterFn reg_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn trace_fn;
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
    if (init_info->get_proc_address == NULL || init_info->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    reg_fn = (NovaLanguageRegisterFn)init_info->get_proc_address("nova_language_register_v1");
    alloc_fn = (NovaAllocFn)init_info->get_proc_address("nova_alloc_v1");
    free_fn = (NovaFreeFn)init_info->get_proc_address("nova_free_v1");
    trace_fn = (NovaDebugTraceFn)init_info->get_proc_address("nova_debug_trace_v1");
    if (reg_fn == NULL || alloc_fn == NULL || free_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    g_v1_runtime.token = init_info->library_token;
    g_v1_runtime.alloc_fn = alloc_fn;
    g_v1_runtime.free_fn = free_fn;
    g_v1_runtime.trace_fn = trace_fn;

    memset(&g_v1_table, 0, sizeof(g_v1_table));
    g_v1_table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    g_v1_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_v1_table.abi_minor = NOVA_EXT_ABI_MINOR;
    g_v1_table.capabilities =
        NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (trace_fn != NULL) {
        g_v1_table.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }
    g_v1_table.language_name = NOVA_SUST03_DYN_LANG_NAME;
    g_v1_table.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_DYN_LANG_NAME) - 1u);
    g_v1_table.extension = "s3";
    g_v1_table.extension_len = 2u;
    g_v1_table.user_data = &g_v1_runtime;
    g_v1_table.create = v1_create;
    g_v1_table.destroy = v1_destroy;
    g_v1_table.call = v1_call;
    g_v1_table.get = v1_get;
    g_v1_table.set = v1_set;
    g_v1_table.snapshot = v1_snapshot;
    g_v1_table.restore = v1_restore;

    status = reg_fn(init_info->library_token, &g_v1_table);
    if (status == NOVA_EXT_OK && trace_fn != NULL) {
        trace_fn(init_info->library_token, "sust03-v1-init", 14u);
    }
    return status;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_v1_entry(init_info);
}
#endif
