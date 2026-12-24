#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define REC06_OK_MAGIC UINT64_C(0x52454330364F4B31)
#define REC06_RUNTIME_MAGIC UINT64_C(0x5245433036525431)
#define REC06_SNAP_MAGIC UINT32_C(0x36304352) /* "RC06" */
#define REC06_SNAP_VERSION 1u
#define REC06_SNAP_SIZE 16u
#define REC06_OK_DOMAIN 106u
#define REC06_RUNTIME_SLOTS 4u

typedef struct Rec06Runtime {
    uint64_t magic;
    void* token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    uint32_t generation;
    uint32_t live_instances;
    void* live_ptrs[NOVA_EXT_MAX_ALLOCATIONS];
} Rec06Runtime;

typedef struct Rec06State {
    uint64_t magic;
    int64_t score;
    uint32_t generation;
    uint32_t reserved;
} Rec06State;

typedef struct Rec06StateAlign {
    char pad;
    Rec06State value;
} Rec06StateAlign;

typedef struct Rec06RuntimeAlign {
    char pad;
    Rec06Runtime value;
} Rec06RuntimeAlign;

typedef struct Rec06InitInfoAlign {
    char pad;
    NovaExtensionInitInfo value;
} Rec06InitInfoAlign;

typedef struct Rec06NovaValueAlign {
    char pad;
    NovaValue value;
} Rec06NovaValueAlign;

typedef struct Rec06U32Align {
    char pad;
    uint32_t value;
} Rec06U32Align;

typedef char nova_rec06_state_size_check[(sizeof(Rec06State) == 24u) ? 1 : -1];
typedef char nova_rec06_snap_size_check[(REC06_SNAP_SIZE == 16u) ? 1 : -1];
typedef char nova_rec06_init_req_check[(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                                        NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo))
                                           ? 1
                                           : -1];

#define REC06_STATE_ALIGN (offsetof(Rec06StateAlign, value))
#define REC06_RUNTIME_ALIGN (offsetof(Rec06RuntimeAlign, value))
#define REC06_INIT_INFO_ALIGN (offsetof(Rec06InitInfoAlign, value))
#define REC06_NOVA_VALUE_ALIGN (offsetof(Rec06NovaValueAlign, value))
#define REC06_U32_ALIGN (offsetof(Rec06U32Align, value))

static Rec06Runtime g_rec06_runtimes[REC06_RUNTIME_SLOTS];
static uint32_t g_rec06_next_slot;
static uint32_t g_rec06_generation;

static int is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && align != 0u && ((align & (align - 1u)) == 0u) &&
            (((uintptr_t)ptr) & (align - 1u)) == 0u)
               ? 1
               : 0;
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
    for (i = 0u; i < 8u; ++i) {
        dst[i] = (uint8_t)((v >> (i * 8u)) & UINT64_C(0xFF));
    }
}

static uint32_t read_u32le(const uint8_t* src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8u) | ((uint32_t)src[2] << 16u) | ((uint32_t)src[3] << 24u);
}

static uint64_t read_u64le(const uint8_t* src) {
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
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

static int validate_runtime(const void* user_data, const Rec06Runtime** out_rt) {
    const Rec06Runtime* rt;
    if (!is_aligned(user_data, REC06_RUNTIME_ALIGN)) {
        return 0;
    }
    rt = (const Rec06Runtime*)user_data;
    if (rt->magic != REC06_RUNTIME_MAGIC || rt->token == NULL || rt->alloc_fn == NULL || rt->free_fn == NULL ||
        rt->generation == 0u) {
        return 0;
    }
    if (out_rt != NULL) {
        *out_rt = rt;
    }
    return 1;
}

static int find_live_instance(const Rec06Runtime* rt, const void* instance, uint32_t* out_index) {
    uint32_t i;
    uint32_t limit = rt->live_instances < NOVA_EXT_MAX_ALLOCATIONS ? rt->live_instances : NOVA_EXT_MAX_ALLOCATIONS;
    for (i = 0u; i < limit; ++i) {
        if (rt->live_ptrs[i] == instance) {
            if (out_index != NULL) {
                *out_index = i;
            }
            return 1;
        }
    }
    return 0;
}

static int validate_instance(void* instance, void* user_data, Rec06State** out_state) {
    const Rec06Runtime* rt = NULL;
    Rec06State* st;
    if (!is_aligned(instance, REC06_STATE_ALIGN) || !validate_runtime(user_data, &rt)) {
        return 0;
    }
    if (!find_live_instance(rt, instance, NULL)) {
        return 0;
    }
    st = (Rec06State*)instance;
    if (st->magic != REC06_OK_MAGIC || st->generation != rt->generation || st->reserved != 0u) {
        return 0;
    }
    *out_state = st;
    return 1;
}

static uint32_t select_runtime_slot(void* token) {
    uint32_t i;
    for (i = 0u; i < REC06_RUNTIME_SLOTS; ++i) {
        if (g_rec06_runtimes[i].magic == REC06_RUNTIME_MAGIC && g_rec06_runtimes[i].token == token &&
            g_rec06_runtimes[i].live_instances == 0u) {
            return i;
        }
    }
    for (i = 0u; i < REC06_RUNTIME_SLOTS; ++i) {
        if (g_rec06_runtimes[i].magic == 0u) {
            return i;
        }
    }
    for (i = 0u; i < REC06_RUNTIME_SLOTS; ++i) {
        uint32_t idx = (g_rec06_next_slot + i) % REC06_RUNTIME_SLOTS;
        if (g_rec06_runtimes[idx].live_instances == 0u) {
            return idx;
        }
    }
    return REC06_RUNTIME_SLOTS;
}

static void* rec06_create(void* user_data) {
    Rec06Runtime* rt;
    void* mem = NULL;
    Rec06State* st;
    uint32_t req_align;
    if (!validate_runtime(user_data, NULL)) {
        return NULL;
    }
    rt = (Rec06Runtime*)user_data;
    if (rt->live_instances >= NOVA_EXT_MAX_ALLOCATIONS) {
        return NULL;
    }
    req_align = (uint32_t)(REC06_STATE_ALIGN < 8u ? 8u : REC06_STATE_ALIGN);
    if (rt->alloc_fn(rt->token, REC06_OK_DOMAIN, (uint32_t)sizeof(Rec06State), req_align, &mem) != NOVA_EXT_OK ||
        mem == NULL) {
        return NULL;
    }
    if (!is_aligned(mem, REC06_STATE_ALIGN)) {
        (void)rt->free_fn(rt->token, REC06_OK_DOMAIN, mem);
        return NULL;
    }
    st = (Rec06State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = REC06_OK_MAGIC;
    st->score = 7;
    st->generation = rt->generation;
    st->reserved = 0u;
    rt->live_ptrs[rt->live_instances] = st;
    rt->live_instances += 1u;
    return st;
}

static void rec06_destroy(void* instance, void* user_data) {
    Rec06Runtime* rt;
    Rec06State* st = NULL;
    uint32_t live_idx = 0u;
    if (!validate_instance(instance, user_data, &st)) {
        return;
    }
    rt = (Rec06Runtime*)user_data;
    if (!find_live_instance(rt, instance, &live_idx)) {
        return;
    }
    rt->live_instances -= 1u;
    rt->live_ptrs[live_idx] = rt->live_ptrs[rt->live_instances];
    rt->live_ptrs[rt->live_instances] = NULL;
    memset(st, 0, sizeof(*st));
    (void)rt->free_fn(rt->token, REC06_OK_DOMAIN, instance);
}

static int32_t rec06_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                          const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    Rec06State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || method_name == NULL || method_len == 0u ||
        !is_aligned(out_result, REC06_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (arg_count > 0u && !is_aligned(args, REC06_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(method_name, method_len, "add_score")) {
        int64_t next;
        if (arg_count != 1u || args[0].kind != NOVA_VALUE_KIND_INT64 || args[0].reserved != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (!checked_add_i64(st->score, args[0].int_value, &next)) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        st->score = next;
        set_int(out_result, next);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t rec06_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                         NovaValue* out_value) {
    Rec06State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || property_name == NULL || property_len == 0u ||
        !is_aligned(out_value, REC06_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score")) {
        set_int(out_value, st->score);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t rec06_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                         const NovaValue* value) {
    Rec06State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || property_name == NULL || property_len == 0u ||
        !is_aligned(value, REC06_NOVA_VALUE_ALIGN)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score")) {
        if (value->kind != NOVA_VALUE_KIND_INT64 || value->reserved != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t rec06_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                              uint32_t* out_written) {
    Rec06State* st = NULL;
    if (!validate_instance(instance, user_data, &st) || (out_bytes == NULL && out_written == NULL) ||
        (out_bytes == NULL && out_capacity != 0u) ||
        (out_written != NULL && !is_aligned(out_written, REC06_U32_ALIGN))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_written != NULL) {
        *out_written = REC06_SNAP_SIZE;
    }
    if (out_bytes == NULL || out_capacity < REC06_SNAP_SIZE) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, REC06_SNAP_MAGIC);
    write_u32le(out_bytes + 4u, REC06_SNAP_VERSION);
    write_u64le(out_bytes + 8u, (uint64_t)st->score);
    return NOVA_EXT_OK;
}

static int32_t rec06_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    Rec06State* st = NULL;
    uint32_t magic;
    uint32_t version;
    if (!validate_instance(instance, user_data, &st) || bytes == NULL || byte_count != REC06_SNAP_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = read_u32le(bytes);
    version = read_u32le(bytes + 4u);
    if (magic != REC06_SNAP_MAGIC || version != REC06_SNAP_VERSION) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    st->score = read_i64le(bytes + 8u);
    return NOVA_EXT_OK;
}

int32_t nova_sust03_rec06_ok_entry(const NovaExtensionInitInfo* init_info) {
    NovaExtensionInitInfo local_info;
    uint32_t init_size = 0u;
    NovaLanguageRegisterFn reg_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaLanguageTableV1 table;
    uint32_t slot_idx;
    int32_t status;
    static const char kExt[] = "r6";

    if (!is_aligned(init_info, REC06_INIT_INFO_ALIGN)) {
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
    if (reg_fn == NULL || alloc_fn == NULL || free_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    slot_idx = select_runtime_slot(local_info.library_token);
    if (slot_idx >= REC06_RUNTIME_SLOTS) {
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }

    memset(&table, 0, sizeof(table));
    table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table.abi_major = NOVA_EXT_ABI_MAJOR;
    table.abi_minor = NOVA_EXT_ABI_MINOR;
    table.capabilities = NOVA_LANG_CAP_COMPILE_SOURCE;
    table.language_name = NOVA_SUST03_REC06_LANG_NAME;
    table.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_REC06_LANG_NAME) - 1u);
    table.extension = kExt;
    table.extension_len = (uint32_t)(sizeof(kExt) - 1u);
    table.user_data = &g_rec06_runtimes[slot_idx];
    table.create = rec06_create;
    table.destroy = rec06_destroy;
    table.call = rec06_call;
    table.get = rec06_get;
    table.set = rec06_set;
    table.snapshot = rec06_snapshot;
    table.restore = rec06_restore;

    status = reg_fn(local_info.library_token, &table);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    g_rec06_generation = (g_rec06_generation == UINT32_MAX) ? 1u : (g_rec06_generation + 1u);
    memset(&g_rec06_runtimes[slot_idx], 0, sizeof(g_rec06_runtimes[slot_idx]));
    g_rec06_runtimes[slot_idx].magic = REC06_RUNTIME_MAGIC;
    g_rec06_runtimes[slot_idx].token = local_info.library_token;
    g_rec06_runtimes[slot_idx].alloc_fn = alloc_fn;
    g_rec06_runtimes[slot_idx].free_fn = free_fn;
    g_rec06_runtimes[slot_idx].generation = g_rec06_generation;
    g_rec06_runtimes[slot_idx].live_instances = 0u;
    g_rec06_next_slot = (slot_idx + 1u) % REC06_RUNTIME_SLOTS;
    return NOVA_EXT_OK;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_rec06_ok_entry(init_info);
}
#endif
