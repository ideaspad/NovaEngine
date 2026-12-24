#include "sust03_plugins.h"
#include "engine_c_api.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define V1_STATE_MAGIC UINT64_C(0x5333563130303031)
#define V1_RUNTIME_MAGIC UINT64_C(0x5333525431303031)
#define V1_SNAP_MAGIC UINT32_C(0x3133534E) /* "NS31" */
#define V1_SNAP_VERSION 1u
#define V1_SNAP_HEADER_SIZE 28u
#define V1_NAME_CAPACITY 32u
#define V1_OWNER_DOMAIN 101u
#define V1_RUNTIME_SLOTS 4u

typedef struct V1Runtime {
    uint64_t magic;
    void* token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn trace_fn;
    uint32_t generation;
    uint32_t live_instances;
    void* live_ptrs[NOVA_EXT_MAX_ALLOCATIONS];
} V1Runtime;

typedef struct V1State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    uint32_t name_len;
    uint32_t reserved; /* Bound to owning V1Runtime generation */
    char name[V1_NAME_CAPACITY];
} V1State;

typedef struct V1StateAlign {
    char pad;
    V1State value;
} V1StateAlign;

typedef struct V1RuntimeAlign {
    char pad;
    V1Runtime value;
} V1RuntimeAlign;

typedef struct V1InitInfoAlign {
    char pad;
    NovaExtensionInitInfo value;
} V1InitInfoAlign;

typedef struct V1NovaValueAlign {
    char pad;
    NovaValue value;
} V1NovaValueAlign;

typedef struct V1U32Align {
    char pad;
    uint32_t value;
} V1U32Align;

typedef char nova_v1_state_size_check[(sizeof(V1State) == 64u) ? 1 : -1];
typedef char nova_v1_snap_size_check[(V1_SNAP_HEADER_SIZE <= UINT32_MAX - V1_NAME_CAPACITY) ? 1 : -1];
typedef char nova_v1_init_req_check[(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                                     NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo))
                                        ? 1
                                        : -1];

#define V1_STATE_ALIGN (offsetof(V1StateAlign, value))
#define V1_RUNTIME_ALIGN (offsetof(V1RuntimeAlign, value))
#define V1_INIT_INFO_ALIGN (offsetof(V1InitInfoAlign, value))
#define V1_NOVA_VALUE_ALIGN (offsetof(V1NovaValueAlign, value))
#define V1_U32_ALIGN (offsetof(V1U32Align, value))

static V1Runtime g_v1_runtimes[V1_RUNTIME_SLOTS];
static uint32_t g_v1_next_slot;
static uint32_t g_v1_generation;
const NovaExtensionIdentity nova_sust03_v1_identity = NOVA_EXTENSION_GENERATED_IDENTITY;
NovaSust03Audit nova_sust03_v1_audit;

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

static int validate_runtime(const void* user_data, const V1Runtime** out_rt) {
    const V1Runtime* rt;
    if (!is_aligned(user_data, V1_RUNTIME_ALIGN)) {
        return 0;
    }
    rt = (const V1Runtime*)user_data;
    if (rt->magic != V1_RUNTIME_MAGIC || rt->token == NULL || rt->alloc_fn == NULL || rt->free_fn == NULL ||
        rt->generation == 0u) {
        return 0;
    }
    if (out_rt != NULL) {
        *out_rt = rt;
    }
    return 1;
}

static int find_live_instance(const V1Runtime* rt, const void* instance, uint32_t* out_index) {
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

static int validate_instance(void* instance, void* user_data, V1State** out_state) {
    const V1Runtime* rt = NULL;
    V1State* st;
    if (!is_aligned(instance, V1_STATE_ALIGN) || !validate_runtime(user_data, &rt)) {
        return 0;
    }
    if (!find_live_instance(rt, instance, NULL)) {
        return 0;
    }
    st = (V1State*)instance;
    if (st->magic != V1_STATE_MAGIC || st->reserved != rt->generation || st->name_len > V1_NAME_CAPACITY) {
        return 0;
    }
    *out_state = st;
    return 1;
}

static uint32_t select_runtime_slot(void* token) {
    uint32_t i;
    for (i = 0; i < V1_RUNTIME_SLOTS; ++i) {
        if (g_v1_runtimes[i].magic == V1_RUNTIME_MAGIC && g_v1_runtimes[i].token == token &&
            g_v1_runtimes[i].live_instances == 0u) {
            return i;
        }
    }
    for (i = 0; i < V1_RUNTIME_SLOTS; ++i) {
        if (g_v1_runtimes[i].magic == 0u) {
            return i;
        }
    }
    for (i = 0; i < V1_RUNTIME_SLOTS; ++i) {
        uint32_t idx = (g_v1_next_slot + i) % V1_RUNTIME_SLOTS;
        if (g_v1_runtimes[idx].live_instances == 0u) {
            return idx;
        }
    }
    return V1_RUNTIME_SLOTS;
}

static void* v1_create(void* user_data) {
    V1Runtime* rt;
    void* mem = NULL;
    V1State* st;
    uint32_t req_align;
    static const char kDefaultName[] = "sust03-v1";
    if (!validate_runtime(user_data, NULL)) {
        return NULL;
    }
    rt = (V1Runtime*)user_data;
    if (rt->live_instances >= NOVA_EXT_MAX_ALLOCATIONS) {
        return NULL;
    }
    req_align = (uint32_t)(V1_STATE_ALIGN < 8u ? 8u : V1_STATE_ALIGN);
    if (rt->alloc_fn(rt->token, V1_OWNER_DOMAIN, (uint32_t)sizeof(V1State), req_align, &mem) != NOVA_EXT_OK ||
        mem == NULL) {
        return NULL;
    }
    if (!is_aligned(mem, V1_STATE_ALIGN)) {
        (void)rt->free_fn(rt->token, V1_OWNER_DOMAIN, mem);
        return NULL;
    }
    st = (V1State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V1_STATE_MAGIC;
    st->score = 0;
    st->counter = 0;
    st->name_len = (uint32_t)(sizeof(kDefaultName) - 1u);
    st->reserved = rt->generation;
    memcpy(st->name, kDefaultName, sizeof(kDefaultName) - 1u);
    rt->live_ptrs[rt->live_instances] = st;
    rt->live_instances += 1u;
    sat_inc_u32(&nova_sust03_v1_audit.created);
    return st;
}

static void v1_destroy(void* instance, void* user_data) {
    V1Runtime* rt;
    V1State* st = NULL;
    uint32_t live_idx = 0u;
    if (!validate_instance(instance, user_data, &st)) {
        return;
    }
    rt = (V1Runtime*)user_data;
    if (!find_live_instance(rt, instance, &live_idx)) {
        return;
    }
    rt->live_instances -= 1u;
    rt->live_ptrs[live_idx] = rt->live_ptrs[rt->live_instances];
    rt->live_ptrs[rt->live_instances] = NULL;
    memset(st, 0, sizeof(*st));
    if (rt->free_fn(rt->token, V1_OWNER_DOMAIN, instance) == NOVA_EXT_OK) {
        sat_inc_u32(&nova_sust03_v1_audit.freed);
    }
}

static int32_t v1_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V1State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || method_name == NULL || method_len == 0u ||
        !is_aligned(out_result, V1_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (arg_count > 0u && !is_aligned(args, V1_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(method_name, method_len, "add_score")) {
        int64_t next;
        if (arg_count != 1u || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (st->counter == INT64_MAX || !checked_add_i64(st->score, args[0].int_value, &next)) {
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
        set_int(out_result, 1);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v1_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      NovaValue* out_value) {
    V1State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || property_name == NULL || property_len == 0u ||
        !is_aligned(out_value, V1_NOVA_VALUE_ALIGN)) {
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
    V1State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || property_name == NULL || property_len == 0u ||
        !is_aligned(value, V1_NOVA_VALUE_ALIGN)) {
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
    V1State* st = NULL;
    uint32_t needed;
    if (!validate_instance(instance, user_data, &st) || (out_bytes == NULL && out_written == NULL) ||
        (out_bytes == NULL && out_capacity != 0u) ||
        (out_written != NULL && !is_aligned(out_written, V1_U32_ALIGN))) {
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
    V1State* st = NULL;
    uint32_t magic;
    uint32_t version;
    uint32_t nlen;
    int64_t score;
    int64_t counter;
    if (!validate_instance(instance, user_data, &st) || bytes == NULL || byte_count < V1_SNAP_HEADER_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = read_u32le(bytes);
    version = read_u32le(bytes + 4u);
    if (magic != V1_SNAP_MAGIC || version != V1_SNAP_VERSION) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    nlen = read_u32le(bytes + 24u);
    if (nlen > V1_NAME_CAPACITY || byte_count - V1_SNAP_HEADER_SIZE != nlen) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    score = read_i64le(bytes + 8u);
    counter = read_i64le(bytes + 16u);
    st->score = score;
    st->counter = counter;
    st->name_len = nlen;
    if (nlen > 0u) {
        memmove(st->name, bytes + V1_SNAP_HEADER_SIZE, nlen);
    }
    if (nlen < V1_NAME_CAPACITY) {
        memset(st->name + nlen, 0, V1_NAME_CAPACITY - nlen);
    }
    sat_inc_u32(&nova_sust03_v1_audit.restored);
    return NOVA_EXT_OK;
}

int32_t nova_sust03_v1_entry(const NovaExtensionInitInfo* init_info) {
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
    static const char kTraceMsg[] = "sust03-v1-init";

    if (!is_aligned(init_info, V1_INIT_INFO_ALIGN)) {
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
    if (slot_idx >= V1_RUNTIME_SLOTS) {
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }

    memset(&table, 0, sizeof(table));
    table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table.abi_major = NOVA_EXT_ABI_MAJOR;
    table.abi_minor = NOVA_EXT_ABI_MINOR;
    table.capabilities =
        NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (trace_fn != NULL) {
        table.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }
    table.language_name = NOVA_SUST03_DYN_LANG_NAME;
    table.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_DYN_LANG_NAME) - 1u);
    table.extension = kExt;
    table.extension_len = (uint32_t)(sizeof(kExt) - 1u);
    table.user_data = &g_v1_runtimes[slot_idx];
    table.create = v1_create;
    table.destroy = v1_destroy;
    table.call = v1_call;
    table.get = v1_get;
    table.set = v1_set;
    table.snapshot = v1_snapshot;
    table.restore = v1_restore;

    status = reg_fn(local_info.library_token, &table);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    g_v1_generation = (g_v1_generation == UINT32_MAX) ? 1u : (g_v1_generation + 1u);
    memset(&g_v1_runtimes[slot_idx], 0, sizeof(g_v1_runtimes[slot_idx]));
    g_v1_runtimes[slot_idx].magic = V1_RUNTIME_MAGIC;
    g_v1_runtimes[slot_idx].token = local_info.library_token;
    g_v1_runtimes[slot_idx].alloc_fn = alloc_fn;
    g_v1_runtimes[slot_idx].free_fn = free_fn;
    g_v1_runtimes[slot_idx].trace_fn = trace_fn;
    g_v1_runtimes[slot_idx].generation = g_v1_generation;
    g_v1_runtimes[slot_idx].live_instances = 0u;
    g_v1_next_slot = (slot_idx + 1u) % V1_RUNTIME_SLOTS;

    if (trace_fn != NULL) {
        trace_fn(local_info.library_token, kTraceMsg, (uint32_t)(sizeof(kTraceMsg) - 1u));
    }
    return NOVA_EXT_OK;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_v1_entry(init_info);
}
#endif
