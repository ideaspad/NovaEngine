#include "sust03_plugins.h"
#include "engine_c_api.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define V2_STATE_MAGIC UINT64_C(0x5333563230303032)
#define V2_SNAP_MAGIC UINT32_C(0x3133534E) /* "NS31" */
#define V2_SNAP_VERSION_1 1u
#define V2_SNAP_VERSION_2 2u
#define V2_SNAP_V1_HEADER_SIZE 28u
#define V2_SNAP_V2_HEADER_SIZE 36u
#define V2_NAME_CAPACITY 32u
#define V2_OWNER_DOMAIN 102u

typedef struct V2Runtime {
    void* token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn trace_fn;
} V2Runtime;

typedef struct V2State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    int64_t bonus;
    uint32_t name_len;
    uint32_t reserved;
    char name[V2_NAME_CAPACITY];
} V2State;

static V2Runtime g_v2_runtime;
static NovaLanguageTableV1 g_v2_table;
const NovaExtensionIdentity nova_sust03_v2_identity = NOVA_EXTENSION_GENERATED_IDENTITY;
NovaSust03Audit nova_sust03_v2_audit;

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

static void* v2_create(void* user_data) {
    V2Runtime* rt = (V2Runtime*)user_data;
    void* mem = NULL;
    V2State* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->token, V2_OWNER_DOMAIN, (uint32_t)sizeof(V2State), 8u, &mem) != NOVA_EXT_OK || mem == NULL) {
        return NULL;
    }
    st = (V2State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V2_STATE_MAGIC;
    st->score = 0;
    st->counter = 0;
    st->bonus = 5;
    st->name_len = 9u;
    memcpy(st->name, "sust03-v2", 9u);
    ++nova_sust03_v2_audit.created;
    return st;
}

static void v2_destroy(void* instance, void* user_data) {
    V2Runtime* rt = (V2Runtime*)user_data;
    V2State* st = (V2State*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != V2_STATE_MAGIC) {
        return;
    }
    st->magic = 0;
    if (rt->free_fn(rt->token, V2_OWNER_DOMAIN, instance) == NOVA_EXT_OK) {
        ++nova_sust03_v2_audit.freed;
    }
}

static int32_t v2_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V2State* st = (V2State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != V2_STATE_MAGIC || method_name == NULL || out_result == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(method_name, method_len, "add_score")) {
        int64_t doubled;
        int64_t next;
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (st->counter == INT64_MAX) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        /* v2 upgraded rule: doubles incoming score delta */
        doubled = (int64_t)((uint64_t)args[0].int_value * UINT64_C(2));
        next = (int64_t)((uint64_t)st->score + (uint64_t)doubled);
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
        set_int(out_result, 2);
        return NOVA_EXT_OK;
    }
    if (name_eq(method_name, method_len, "v2_bonus")) {
        int64_t next;
        if (arg_count != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        next = (int64_t)((uint64_t)st->score + (uint64_t)st->bonus);
        st->score = next;
        set_int(out_result, next);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v2_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      NovaValue* out_value) {
    V2State* st = (V2State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != V2_STATE_MAGIC || property_name == NULL || out_value == NULL) {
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
    if (name_eq(property_name, property_len, "bonus")) {
        set_int(out_value, st->bonus);
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "version")) {
        set_int(out_value, 2);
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

static int32_t v2_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      const NovaValue* value) {
    V2State* st = (V2State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != V2_STATE_MAGIC || property_name == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score")) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "bonus")) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->bonus = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_eq(property_name, property_len, "name")) {
        if (value->kind != NOVA_VALUE_KIND_STRING || value->string_length > V2_NAME_CAPACITY ||
            (value->string_length > 0u && value->string_data == NULL)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (value->string_length > 0u) {
            memmove(st->name, value->string_data, value->string_length);
        }
        if (value->string_length < V2_NAME_CAPACITY) {
            memset(st->name + value->string_length, 0, V2_NAME_CAPACITY - value->string_length);
        }
        st->name_len = value->string_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v2_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                           uint32_t* out_written) {
    V2State* st = (V2State*)instance;
    uint32_t needed;
    (void)user_data;
    if (st == NULL || st->magic != V2_STATE_MAGIC || (out_bytes == NULL && out_written == NULL)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    needed = V2_SNAP_V2_HEADER_SIZE + st->name_len;
    if (out_written != NULL) {
        *out_written = needed;
    }
    if (out_bytes == NULL || out_capacity < needed) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, V2_SNAP_MAGIC);
    write_u32le(out_bytes + 4u, V2_SNAP_VERSION_2);
    write_u64le(out_bytes + 8u, (uint64_t)st->score);
    write_u64le(out_bytes + 16u, (uint64_t)st->counter);
    write_u64le(out_bytes + 24u, (uint64_t)st->bonus);
    write_u32le(out_bytes + 32u, st->name_len);
    if (st->name_len > 0u) {
        memcpy(out_bytes + V2_SNAP_V2_HEADER_SIZE, st->name, st->name_len);
    }
    return NOVA_EXT_OK;
}

static int32_t v2_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V2State* st = (V2State*)instance;
    uint32_t magic;
    uint32_t version;
    (void)user_data;
    if (st == NULL || st->magic != V2_STATE_MAGIC || bytes == NULL || byte_count < V2_SNAP_V1_HEADER_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = read_u32le(bytes);
    version = read_u32le(bytes + 4u);
    if (magic != V2_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (version == V2_SNAP_VERSION_1) {
        /* Backwards-compatible v1 -> v2 state migration */
        uint32_t nlen = read_u32le(bytes + 24u);
        if (nlen > V2_NAME_CAPACITY || byte_count != V2_SNAP_V1_HEADER_SIZE + nlen) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = (int64_t)read_u64le(bytes + 8u);
        st->counter = (int64_t)read_u64le(bytes + 16u);
        st->bonus = 5;
        st->name_len = nlen;
        if (nlen > 0u) {
            memcpy(st->name, bytes + V2_SNAP_V1_HEADER_SIZE, nlen);
        }
        ++nova_sust03_v2_audit.restored;
        return NOVA_EXT_OK;
    }
    if (version == V2_SNAP_VERSION_2) {
        uint32_t nlen;
        if (byte_count < V2_SNAP_V2_HEADER_SIZE) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        nlen = read_u32le(bytes + 32u);
        if (nlen > V2_NAME_CAPACITY || byte_count != V2_SNAP_V2_HEADER_SIZE + nlen) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = (int64_t)read_u64le(bytes + 8u);
        st->counter = (int64_t)read_u64le(bytes + 16u);
        st->bonus = (int64_t)read_u64le(bytes + 24u);
        st->name_len = nlen;
        if (nlen > 0u) {
            memcpy(st->name, bytes + V2_SNAP_V2_HEADER_SIZE, nlen);
        }
        ++nova_sust03_v2_audit.restored;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_STATE;
}

int32_t nova_sust03_v2_entry(const NovaExtensionInitInfo* init_info) {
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
    g_v2_runtime.token = init_info->library_token;
    g_v2_runtime.alloc_fn = alloc_fn;
    g_v2_runtime.free_fn = free_fn;
    g_v2_runtime.trace_fn = trace_fn;

    memset(&g_v2_table, 0, sizeof(g_v2_table));
    g_v2_table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    g_v2_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_v2_table.abi_minor = NOVA_EXT_ABI_MINOR;
    g_v2_table.capabilities = NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_STATIC_TYPING |
                              NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (trace_fn != NULL) {
        g_v2_table.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }
    g_v2_table.language_name = NOVA_SUST03_DYN_LANG_NAME;
    g_v2_table.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_DYN_LANG_NAME) - 1u);
    g_v2_table.extension = "s3";
    g_v2_table.extension_len = 2u;
    g_v2_table.user_data = &g_v2_runtime;
    g_v2_table.create = v2_create;
    g_v2_table.destroy = v2_destroy;
    g_v2_table.call = v2_call;
    g_v2_table.get = v2_get;
    g_v2_table.set = v2_set;
    g_v2_table.snapshot = v2_snapshot;
    g_v2_table.restore = v2_restore;

    status = reg_fn(init_info->library_token, &g_v2_table);
    if (status == NOVA_EXT_OK && trace_fn != NULL) {
        trace_fn(init_info->library_token, "sust03-v2-init", 14u);
    }
    return status;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_v2_entry(init_info);
}
#endif
