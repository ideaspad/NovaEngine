#include "sust03_plugins.h"
#include "engine_c_api.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define V2_STATE_MAGIC UINT64_C(0x5333563230303032)
#define V2_RUNTIME_MAGIC UINT64_C(0x5333525432303032)
#define V2_SNAP_MAGIC UINT32_C(0x3133534E) /* "NS31" */
#define V2_SNAP_VERSION_1 1u
#define V2_SNAP_VERSION_2 2u
#define V2_SNAP_V1_HEADER_SIZE 28u
#define V2_SNAP_V2_HEADER_SIZE 36u
#define V2_NAME_CAPACITY 32u
#define V2_OWNER_DOMAIN 102u
#define V2_RUNTIME_SLOTS 4u

typedef struct V2Runtime {
    uint64_t magic;
    void* token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn trace_fn;
    uint32_t generation;
    uint32_t live_instances;
    void* live_ptrs[NOVA_EXT_MAX_ALLOCATIONS];
} V2Runtime;

typedef struct V2State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    int64_t bonus;
    uint32_t name_len;
    uint32_t reserved; /* Bound to owning V2Runtime generation */
    char name[V2_NAME_CAPACITY];
} V2State;

typedef struct V2StateAlign {
    char pad;
    V2State value;
} V2StateAlign;

typedef struct V2RuntimeAlign {
    char pad;
    V2Runtime value;
} V2RuntimeAlign;

typedef struct V2InitInfoAlign {
    char pad;
    NovaExtensionInitInfo value;
} V2InitInfoAlign;

typedef struct V2NovaValueAlign {
    char pad;
    NovaValue value;
} V2NovaValueAlign;

typedef struct V2U32Align {
    char pad;
    uint32_t value;
} V2U32Align;

typedef char nova_v2_state_size_check[(sizeof(V2State) == 72u) ? 1 : -1];
typedef char nova_v2_snap_size_check[(V2_SNAP_V2_HEADER_SIZE <= UINT32_MAX - V2_NAME_CAPACITY) ? 1 : -1];
typedef char nova_v2_init_req_check[(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                                     NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo))
                                        ? 1
                                        : -1];

#define V2_STATE_ALIGN (offsetof(V2StateAlign, value))
#define V2_RUNTIME_ALIGN (offsetof(V2RuntimeAlign, value))
#define V2_INIT_INFO_ALIGN (offsetof(V2InitInfoAlign, value))
#define V2_NOVA_VALUE_ALIGN (offsetof(V2NovaValueAlign, value))
#define V2_U32_ALIGN (offsetof(V2U32Align, value))

static V2Runtime g_v2_runtimes[V2_RUNTIME_SLOTS];
static uint32_t g_v2_next_slot;
static uint32_t g_v2_generation;
const NovaExtensionIdentity nova_sust03_v2_identity = NOVA_EXTENSION_GENERATED_IDENTITY;
NovaSust03Audit nova_sust03_v2_audit;

static int is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && align != 0u && (((uintptr_t)ptr) & (align - 1u)) == 0u) ? 1 : 0;
}

static void sat_inc_u32(uint32_t* counter) {
    if (*counter < UINT32_MAX) {
        *counter += 1u;
    }
}

static int checked_add_i64(int64_t a, int64_t b, int64_t* out) {
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) {
        return 0;
    }
    *out = a + b;
    return 1;
}

static int checked_mul2_i64(int64_t v, int64_t* out) {
    if (v > INT64_MAX / 2 || v < INT64_MIN / 2) {
        return 0;
    }
    *out = v * 2;
    return 1;
}

static void write_u32le(uint8_t* dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8u) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16u) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static void write_u64le(uint8_t* dst, uint64_t v) {
    uint32_t i;
    for (i = 0; i < 8u; ++i) {
        dst[i] = (uint8_t)((v >> (i * 8u)) & UINT64_C(0xFF));
    }
}

static uint32_t read_u32le(const uint8_t* src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8u) | ((uint32_t)src[2] << 16u) | ((uint32_t)src[3] << 24u);
}

static uint64_t read_u64le(const uint8_t* src) {
    uint64_t v = 0;
    uint32_t i;
    for (i = 0; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static int64_t read_i64le(const uint8_t* src) {
    uint64_t u = read_u64le(src);
    if (u <= (uint64_t)INT64_MAX) {
        return (int64_t)u;
    }
    return -(int64_t)(UINT64_MAX - u) - 1;
}

static int name_eq(const char* a, uint32_t len, const char* b) {
    size_t blen = strlen(b);
    return (a != NULL && (size_t)len == blen && memcmp(a, b, blen) == 0) ? 1 : 0;
}

static void set_int(NovaValue* out, int64_t v) {
    memset(out, 0, sizeof(*out));
    out->kind = NOVA_VALUE_KIND_INT64;
    out->int_value = v;
}

static int validate_runtime(const void* user_data, const V2Runtime** out_rt) {
    const V2Runtime* rt;
    if (!is_aligned(user_data, V2_RUNTIME_ALIGN)) {
        return 0;
    }
    rt = (const V2Runtime*)user_data;
    if (rt->magic != V2_RUNTIME_MAGIC || rt->token == NULL || rt->alloc_fn == NULL || rt->free_fn == NULL ||
        rt->generation == 0u) {
        return 0;
    }
    if (out_rt != NULL) {
        *out_rt = rt;
    }
    return 1;
}

static int find_live_instance(const V2Runtime* rt, const void* instance, uint32_t* out_index) {
    uint32_t i;
    uint32_t limit = rt->live_instances < NOVA_EXT_MAX_ALLOCATIONS ? rt->live_instances : NOVA_EXT_MAX_ALLOCATIONS;
    for (i = 0; i < limit; ++i) {
        if (rt->live_ptrs[i] == instance) {
            if (out_index != NULL) {
                *out_index = i;
            }
            return 1;
        }
    }
    return 0;
}

static int validate_instance(void* instance, void* user_data, V2State** out_state) {
    const V2Runtime* rt = NULL;
    V2State* st;
    if (!is_aligned(instance, V2_STATE_ALIGN) || !validate_runtime(user_data, &rt)) {
        return 0;
    }
    if (!find_live_instance(rt, instance, NULL)) {
        return 0;
    }
    st = (V2State*)instance;
    if (st->magic != V2_STATE_MAGIC || st->reserved != rt->generation || st->name_len > V2_NAME_CAPACITY) {
        return 0;
    }
    *out_state = st;
    return 1;
}

static uint32_t select_runtime_slot(void* token) {
    uint32_t i;
    for (i = 0; i < V2_RUNTIME_SLOTS; ++i) {
        if (g_v2_runtimes[i].magic == V2_RUNTIME_MAGIC && g_v2_runtimes[i].token == token &&
            g_v2_runtimes[i].live_instances == 0u) {
            return i;
        }
    }
    for (i = 0; i < V2_RUNTIME_SLOTS; ++i) {
        if (g_v2_runtimes[i].magic == 0u) {
            return i;
        }
    }
    for (i = 0; i < V2_RUNTIME_SLOTS; ++i) {
        uint32_t idx = (g_v2_next_slot + i) % V2_RUNTIME_SLOTS;
        if (g_v2_runtimes[idx].live_instances == 0u) {
            return idx;
        }
    }
    return V2_RUNTIME_SLOTS;
}

static void* v2_create(void* user_data) {
    V2Runtime* rt;
    void* mem = NULL;
    V2State* st;
    uint32_t req_align;
    static const char kDefaultName[] = "sust03-v2";
    if (!validate_runtime(user_data, NULL)) {
        return NULL;
    }
    rt = (V2Runtime*)user_data;
    if (rt->live_instances >= NOVA_EXT_MAX_ALLOCATIONS) {
        return NULL;
    }
    req_align = (uint32_t)(V2_STATE_ALIGN < 8u ? 8u : V2_STATE_ALIGN);
    if (rt->alloc_fn(rt->token, V2_OWNER_DOMAIN, (uint32_t)sizeof(V2State), req_align, &mem) != NOVA_EXT_OK ||
        mem == NULL) {
        return NULL;
    }
    if (!is_aligned(mem, V2_STATE_ALIGN)) {
        (void)rt->free_fn(rt->token, V2_OWNER_DOMAIN, mem);
        return NULL;
    }
    st = (V2State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V2_STATE_MAGIC;
    st->score = 0;
    st->counter = 0;
    st->bonus = 5;
    st->name_len = (uint32_t)(sizeof(kDefaultName) - 1u);
    st->reserved = rt->generation;
    memcpy(st->name, kDefaultName, sizeof(kDefaultName) - 1u);
    rt->live_ptrs[rt->live_instances] = st;
    rt->live_instances += 1u;
    sat_inc_u32(&nova_sust03_v2_audit.created);
    return st;
}

static void v2_destroy(void* instance, void* user_data) {
    V2Runtime* rt;
    V2State* st = NULL;
    uint32_t live_idx = 0u;
    if (!validate_instance(instance, user_data, &st)) {
        return;
    }
    rt = (V2Runtime*)user_data;
    if (!find_live_instance(rt, instance, &live_idx)) {
        return;
    }
    rt->live_instances -= 1u;
    rt->live_ptrs[live_idx] = rt->live_ptrs[rt->live_instances];
    rt->live_ptrs[rt->live_instances] = NULL;
    memset(st, 0, sizeof(*st));
    if (rt->free_fn(rt->token, V2_OWNER_DOMAIN, instance) == NOVA_EXT_OK) {
        sat_inc_u32(&nova_sust03_v2_audit.freed);
    }
}

static int32_t v2_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V2State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || method_name == NULL || method_len == 0u ||
        !is_aligned(out_result, V2_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (arg_count > 0u && !is_aligned(args, V2_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(method_name, method_len, "add_score")) {
        int64_t doubled;
        int64_t next;
        if (arg_count != 1u || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        /* v2 upgraded rule: doubles incoming score delta */
        if (st->counter == INT64_MAX || !checked_mul2_i64(args[0].int_value, &doubled) ||
            !checked_add_i64(st->score, doubled, &next)) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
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
        if (!checked_add_i64(st->score, st->bonus, &next)) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        st->score = next;
        set_int(out_result, next);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v2_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      NovaValue* out_value) {
    V2State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || property_name == NULL || property_len == 0u ||
        !is_aligned(out_value, V2_NOVA_VALUE_ALIGN)) {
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
    V2State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || property_name == NULL || property_len == 0u ||
        !is_aligned(value, V2_NOVA_VALUE_ALIGN)) {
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
    V2State* st = NULL;
    uint32_t needed;
    if (!validate_instance(instance, user_data, &st) || (out_bytes == NULL && out_written == NULL) ||
        (out_bytes == NULL && out_capacity != 0u) ||
        (out_written != NULL && !is_aligned(out_written, V2_U32_ALIGN))) {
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
    V2State* st = NULL;
    uint32_t magic;
    uint32_t version;
    if (!validate_instance(instance, user_data, &st) || bytes == NULL || byte_count < V2_SNAP_V1_HEADER_SIZE) {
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
        int64_t score;
        int64_t counter;
        if (nlen > V2_NAME_CAPACITY || byte_count - V2_SNAP_V1_HEADER_SIZE != nlen) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        score = read_i64le(bytes + 8u);
        counter = read_i64le(bytes + 16u);
        st->score = score;
        st->counter = counter;
        st->bonus = 5;
        st->name_len = nlen;
        if (nlen > 0u) {
            memmove(st->name, bytes + V2_SNAP_V1_HEADER_SIZE, nlen);
        }
        if (nlen < V2_NAME_CAPACITY) {
            memset(st->name + nlen, 0, V2_NAME_CAPACITY - nlen);
        }
        sat_inc_u32(&nova_sust03_v2_audit.restored);
        return NOVA_EXT_OK;
    }
    if (version == V2_SNAP_VERSION_2) {
        uint32_t nlen;
        int64_t score;
        int64_t counter;
        int64_t bonus;
        if (byte_count < V2_SNAP_V2_HEADER_SIZE) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        nlen = read_u32le(bytes + 32u);
        if (nlen > V2_NAME_CAPACITY || byte_count - V2_SNAP_V2_HEADER_SIZE != nlen) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        score = read_i64le(bytes + 8u);
        counter = read_i64le(bytes + 16u);
        bonus = read_i64le(bytes + 24u);
        st->score = score;
        st->counter = counter;
        st->bonus = bonus;
        st->name_len = nlen;
        if (nlen > 0u) {
            memmove(st->name, bytes + V2_SNAP_V2_HEADER_SIZE, nlen);
        }
        if (nlen < V2_NAME_CAPACITY) {
            memset(st->name + nlen, 0, V2_NAME_CAPACITY - nlen);
        }
        sat_inc_u32(&nova_sust03_v2_audit.restored);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_STATE;
}

int32_t nova_sust03_v2_entry(const NovaExtensionInitInfo* init_info) {
    NovaExtensionInitInfo local_info;
    uint32_t init_size = 0u;
    NovaLanguageRegisterFn reg_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn trace_fn;
    NovaLanguageTableV1 table;
    uint32_t slot_idx;
    int32_t status;
    static const char kExt[] = "s3";
    static const char kTraceMsg[] = "sust03-v2-init";

    if (!is_aligned(init_info, V2_INIT_INFO_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memcpy(&init_size, init_info, sizeof(init_size));
    if (init_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    memset(&local_info, 0, sizeof(local_info));
    memcpy(&local_info, init_info,
           (size_t)init_size < sizeof(local_info) ? (size_t)init_size : sizeof(local_info));
    if (local_info.abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (local_info.get_proc_address == NULL || local_info.library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    reg_fn = (NovaLanguageRegisterFn)local_info.get_proc_address("nova_language_register_v1");
    alloc_fn = (NovaAllocFn)local_info.get_proc_address("nova_alloc_v1");
    free_fn = (NovaFreeFn)local_info.get_proc_address("nova_free_v1");
    trace_fn = (NovaDebugTraceFn)local_info.get_proc_address("nova_debug_trace_v1");
    if (reg_fn == NULL || alloc_fn == NULL || free_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    slot_idx = select_runtime_slot(local_info.library_token);
    if (slot_idx >= V2_RUNTIME_SLOTS) {
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }

    memset(&table, 0, sizeof(table));
    table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table.abi_major = NOVA_EXT_ABI_MAJOR;
    table.abi_minor = NOVA_EXT_ABI_MINOR;
    table.capabilities = NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_STATIC_TYPING |
                         NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (trace_fn != NULL) {
        table.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }
    table.language_name = NOVA_SUST03_DYN_LANG_NAME;
    table.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_DYN_LANG_NAME) - 1u);
    table.extension = kExt;
    table.extension_len = (uint32_t)(sizeof(kExt) - 1u);
    table.user_data = &g_v2_runtimes[slot_idx];
    table.create = v2_create;
    table.destroy = v2_destroy;
    table.call = v2_call;
    table.get = v2_get;
    table.set = v2_set;
    table.snapshot = v2_snapshot;
    table.restore = v2_restore;

    status = reg_fn(local_info.library_token, &table);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    g_v2_generation = (g_v2_generation == UINT32_MAX) ? 1u : (g_v2_generation + 1u);
    memset(&g_v2_runtimes[slot_idx], 0, sizeof(g_v2_runtimes[slot_idx]));
    g_v2_runtimes[slot_idx].magic = V2_RUNTIME_MAGIC;
    g_v2_runtimes[slot_idx].token = local_info.library_token;
    g_v2_runtimes[slot_idx].alloc_fn = alloc_fn;
    g_v2_runtimes[slot_idx].free_fn = free_fn;
    g_v2_runtimes[slot_idx].trace_fn = trace_fn;
    g_v2_runtimes[slot_idx].generation = g_v2_generation;
    g_v2_runtimes[slot_idx].live_instances = 0u;
    g_v2_next_slot = (slot_idx + 1u) % V2_RUNTIME_SLOTS;

    if (trace_fn != NULL) {
        trace_fn(local_info.library_token, kTraceMsg, (uint32_t)(sizeof(kTraceMsg) - 1u));
    }
    return NOVA_EXT_OK;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_v2_entry(init_info);
}
#endif
