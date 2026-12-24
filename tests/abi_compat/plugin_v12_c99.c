#include "abi_v1_versions.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define V12_LANG_NAME "c99-v12"
#define V12_EXT_NAME "v12"
#define V12_OWNER_DOMAIN 5u
#define V12_STATE_MAGIC UINT64_C(0x563132504C554732)
#define V12_SNAP_MAGIC UINT32_C(0x56313253)
#define V12_SNAP_SIZE 12u

typedef struct V12Runtime {
    uint32_t initialized;
    uint32_t active_instances;
    uint32_t observed_host_features;
    uint32_t observed_v11_flags;
    uint64_t observed_session_epoch;
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    NovaTelemetryMarkV11Fn telemetry_fn;
    NovaAsyncFenceV12Fn fence_fn;
    uint32_t negotiated_minor;
    uint32_t capabilities;
} V12Runtime;

typedef struct V12State {
    uint64_t magic;
    int64_t score;
    uint64_t live_bytes;
} V12State;

/* Portable strict ISO C99 alignment probes and compile-time checks. */
#define V12_JOIN2(a, b) a##b
#define V12_JOIN(a, b) V12_JOIN2(a, b)
#define V12_STATIC_ASSERT(cond, label) \
    typedef char V12_JOIN(v12_static_assert_, label)[(cond) ? 1 : -1]
#define V12_DEFINE_ALIGN_PROBE(type, tag) \
    typedef struct V12_JOIN(V12AlignProbe_, tag) { \
        char pad; \
        type value; \
    } V12_JOIN(V12AlignProbe_, tag)
#define V12_ALIGNOF(tag) offsetof(V12_JOIN(V12AlignProbe_, tag), value)
#define V12_IS_POW2(val) ((val) != 0u && (((val) & ((val) - 1u)) == 0u))

V12_DEFINE_ALIGN_PROBE(NovaExtensionInitInfo, InitV10);
V12_DEFINE_ALIGN_PROBE(NovaExtensionInitInfoV1_1, InitV11);
V12_DEFINE_ALIGN_PROBE(NovaExtensionInitInfoV1_2, InitV12);
V12_DEFINE_ALIGN_PROBE(NovaLanguageTableV1, TableV10);
V12_DEFINE_ALIGN_PROBE(NovaLanguageTableV1_1, TableV11);
V12_DEFINE_ALIGN_PROBE(NovaLanguageTableV1_2, TableV12);
V12_DEFINE_ALIGN_PROBE(V12Runtime, Runtime);
V12_DEFINE_ALIGN_PROBE(V12State, State);
V12_DEFINE_ALIGN_PROBE(NovaValue, Value);
V12_DEFINE_ALIGN_PROBE(uint32_t, U32);
V12_DEFINE_ALIGN_PROBE(int64_t, I64);
V12_DEFINE_ALIGN_PROBE(uint64_t, U64);

V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(InitV10)), init_v10_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(InitV11)), init_v11_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(InitV12)), init_v12_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(TableV10)), table_v10_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(TableV11)), table_v11_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(TableV12)), table_v12_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(Runtime)), runtime_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(State)), state_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(Value)), value_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(U32)), u32_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(I64)), i64_align_pow2);
V12_STATIC_ASSERT(V12_IS_POW2(V12_ALIGNOF(U64)), u64_align_pow2);
V12_STATIC_ASSERT(V12_ALIGNOF(State) >= 8u && V12_ALIGNOF(State) <= 65536u, state_align_bounds);
V12_STATIC_ASSERT(sizeof(V12State) <= UINT32_MAX, state_size_u32);
V12_STATIC_ASSERT(sizeof(NovaLanguageTableV1) < sizeof(NovaLanguageTableV1_1) &&
                  sizeof(NovaLanguageTableV1_1) < sizeof(NovaLanguageTableV1_2) &&
                  sizeof(NovaLanguageTableV1_2) <= UINT32_MAX,
                  table_sizes_valid);
V12_STATIC_ASSERT(sizeof(V12_LANG_NAME) - 1u <= NOVA_EXT_MAX_LANGUAGE_NAME, lang_name_bounds);
V12_STATIC_ASSERT(sizeof(V12_EXT_NAME) - 1u <= NOVA_EXT_MAX_EXTENSION_LENGTH, ext_name_bounds);

static V12Runtime g_v12_rt;
static uint32_t g_v12_mode = NOVA_COMPAT_MODE_DEGRADE;
static void* g_v12_heap_table = NULL;
static uint32_t g_v12_live_tables = 0u;
static uint32_t g_v12_telemetry_calls = 0u;
static uint32_t g_v12_fence_calls = 0u;
static uint32_t g_v12_last_fence_epoch = 0u;

static int32_t v12_is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && (((uintptr_t)ptr) & ((uintptr_t)align - (uintptr_t)1u)) == (uintptr_t)0u) ? 1 : 0;
}

static int32_t v12_add_i64_checked(int64_t left, int64_t right, int64_t* out_sum) {
    if (out_sum == NULL) {
        return 0;
    }
    if ((right > 0 && left > INT64_MAX - right) || (right < 0 && left < INT64_MIN - right)) {
        return 0;
    }
    *out_sum = left + right;
    return 1;
}

static int32_t v12_mul_i64_nonneg_checked(int64_t left, int64_t right, int64_t* out_prod) {
    if (out_prod == NULL || left < 0 || right < 0) {
        return 0;
    }
    if (right != 0 && left > INT64_MAX / right) {
        return 0;
    }
    *out_prod = left * right;
    return 1;
}

static int32_t v12_str_eq(const char* ptr, uint32_t len, const char* lit) {
    size_t n = strlen(lit);
    if (ptr == NULL || (size_t)len != n) {
        return 0;
    }
    return memcmp(ptr, lit, n) == 0 ? 1 : 0;
}

static void v12_write_u32le(uint8_t* dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void v12_write_u64le(uint8_t* dst, uint64_t v) {
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        dst[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
    }
}

static uint32_t v12_read_u32le(const uint8_t* src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint64_t v12_read_u64le(const uint8_t* src) {
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static int32_t v12_read_init_prefix(const NovaExtensionInitInfo* init_info,
                                    NovaExtensionInitInfoV1_2* out_prefix,
                                    uint32_t* out_declared_size) {
    uint32_t declared_size = 0u;
    size_t copy_size;

    if (init_info == NULL || out_prefix == NULL || out_declared_size == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (!v12_is_aligned(init_info, V12_ALIGNOF(InitV10))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    /* Safe prefix memcpy before any struct dereference (handles heap-exact short buffers). */
    memcpy(&declared_size, init_info, sizeof(declared_size));
    if (NovaExt_IsStructSizeValid(declared_size, NOVA_EXT_INIT_INFO_REQUIRED_SIZE) == 0u) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    memset(out_prefix, 0, sizeof(*out_prefix));
    copy_size = NovaExt_ClampedPrefixSize(declared_size, sizeof(*out_prefix));
    memcpy(out_prefix, init_info, copy_size);
    if (out_prefix->abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (out_prefix->abi_minor >= NOVA_EXT_ABI_MINOR_V1_2) {
        if (!v12_is_aligned(init_info, V12_ALIGNOF(InitV12))) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (NovaExt_IsStructSizeValid(declared_size, NOVA_EXT_INIT_INFO_V1_2_REQUIRED_SIZE) == 0u) {
            return NOVA_EXT_ERR_SHORT_STRUCT;
        }
    } else if (out_prefix->abi_minor >= NOVA_EXT_ABI_MINOR_V1_1) {
        if (!v12_is_aligned(init_info, V12_ALIGNOF(InitV11))) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (NovaExt_IsStructSizeValid(declared_size, NOVA_EXT_INIT_INFO_V1_1_REQUIRED_SIZE) == 0u) {
            return NOVA_EXT_ERR_SHORT_STRUCT;
        }
    }
    if (out_prefix->get_proc_address == NULL || out_prefix->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfo, reserved0) &&
        out_prefix->reserved0 != 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_1, reserved_v11) &&
        out_prefix->reserved_v11 != 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_2, reserved_v12_a) &&
        out_prefix->reserved_v12_a != 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_2, reserved_v12_b) &&
        out_prefix->reserved_v12_b != 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *out_declared_size = declared_size;
    return NOVA_EXT_OK;
}

static void* v12_create(void* user_data) {
    V12Runtime* rt;
    void* mem = NULL;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime))) {
        return NULL;
    }
    rt = (V12Runtime*)user_data;
    if (rt->initialized == 0u || rt->alloc_fn == NULL || rt->free_fn == NULL ||
        rt->library_token == NULL || rt->active_instances == UINT32_MAX) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, V12_OWNER_DOMAIN, (uint32_t)sizeof(V12State),
                     (uint32_t)V12_ALIGNOF(State), &mem) != NOVA_EXT_OK) {
        return NULL;
    }
    if (!v12_is_aligned(mem, V12_ALIGNOF(State))) {
        if (mem != NULL) {
            (void)rt->free_fn(rt->library_token, V12_OWNER_DOMAIN, mem);
        }
        return NULL;
    }
    st = (V12State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V12_STATE_MAGIC;
    st->score = 12;
    st->live_bytes = (uint64_t)sizeof(V12State);
    rt->active_instances += 1u;
    return st;
}

static void v12_destroy(void* instance, void* user_data) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State))) {
        return;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || rt->free_fn == NULL || rt->library_token == NULL ||
        st->magic != V12_STATE_MAGIC) {
        return;
    }
    memset(st, 0, sizeof(*st));
    if (rt->active_instances > 0u) {
        rt->active_instances -= 1u;
    }
    (void)rt->free_fn(rt->library_token, V12_OWNER_DOMAIN, instance);
}

static int32_t v12_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                        const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        !v12_is_aligned(out_result, V12_ALIGNOF(Value)) ||
        method_name == NULL || method_len == 0u ||
        (arg_count > 0u && !v12_is_aligned(args, V12_ALIGNOF(Value)))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v12_str_eq(method_name, method_len, "add_score") != 0) {
        int64_t next_score = 0;
        if (arg_count != 1u || NovaValue_IsWellFormed(&args[0]) == 0u ||
            args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (v12_add_i64_checked(st->score, args[0].int_value, &next_score) == 0) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = next_score;
        if (rt->telemetry_fn != NULL) {
            if (rt->telemetry_fn(rt->library_token, 12u, args[0].int_value) == NOVA_EXT_OK) {
                if (g_v12_telemetry_calls < UINT32_MAX) {
                    g_v12_telemetry_calls += 1u;
                }
            }
        }
        if (rt->fence_fn != NULL) {
            uint32_t epoch = 0u;
            if (rt->fence_fn(rt->library_token, (uint64_t)st->score, &epoch) == NOVA_EXT_OK) {
                if (g_v12_fence_calls < UINT32_MAX) {
                    g_v12_fence_calls += 1u;
                }
                g_v12_last_fence_epoch = epoch;
            }
        }
        memset(out_result, 0, sizeof(*out_result));
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v12_get(void* instance, void* user_data, const char* prop, uint32_t prop_len, NovaValue* out_value) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        !v12_is_aligned(out_value, V12_ALIGNOF(Value)) ||
        prop == NULL || prop_len == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_value, 0, sizeof(*out_value));
    if (v12_str_eq(prop, prop_len, "score") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->score;
        return NOVA_EXT_OK;
    }
    if (v12_str_eq(prop, prop_len, "minor") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = (int64_t)rt->negotiated_minor;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v12_set(void* instance, void* user_data, const char* prop, uint32_t prop_len,
                       const NovaValue* value) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        !v12_is_aligned(value, V12_ALIGNOF(Value)) ||
        prop == NULL || prop_len == 0u || NovaValue_IsWellFormed(value) == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v12_str_eq(prop, prop_len, "score") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v12_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                            uint32_t* out_written) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        (out_written != NULL && !v12_is_aligned(out_written, V12_ALIGNOF(U32)))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if ((out_bytes == NULL && out_written == NULL) || (out_bytes == NULL && out_capacity != 0u)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_written != NULL) {
        *out_written = V12_SNAP_SIZE;
    }
    if (out_bytes == NULL || out_capacity < V12_SNAP_SIZE) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    v12_write_u32le(out_bytes, V12_SNAP_MAGIC);
    v12_write_u64le(out_bytes + 4u, (uint64_t)st->score);
    return NOVA_EXT_OK;
}

static int32_t v12_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        bytes == NULL || byte_count != V12_SNAP_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v12_read_u32le(bytes) != V12_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    st->score = (int64_t)v12_read_u64le(bytes + 4u);
    return NOVA_EXT_OK;
}

static int32_t v12_hot_reload_hook(void* instance, void* user_data, uint32_t generation, int64_t* out_delta) {
    V12Runtime* rt;
    V12State* st;
    int64_t gen_scaled = 0;
    int64_t next_delta = 0;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        !v12_is_aligned(out_delta, V12_ALIGNOF(I64))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v12_mul_i64_nonneg_checked((int64_t)generation, 200, &gen_scaled) == 0 ||
        v12_add_i64_checked(gen_scaled, st->score, &next_delta) == 0) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *out_delta = next_delta;
    return NOVA_EXT_OK;
}

static int32_t v12_memory_stats(void* instance, void* user_data, uint64_t* out_live_bytes) {
    V12Runtime* rt;
    V12State* st;
    if (!v12_is_aligned(user_data, V12_ALIGNOF(Runtime)) ||
        !v12_is_aligned(instance, V12_ALIGNOF(State)) ||
        !v12_is_aligned(out_live_bytes, V12_ALIGNOF(U64))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V12Runtime*)user_data;
    st = (V12State*)instance;
    if (rt->initialized == 0u || st->magic != V12_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *out_live_bytes = st->live_bytes;
    return NOVA_EXT_OK;
}

void nova_v12_plugin_set_mode(uint32_t mode) {
    g_v12_mode = mode;
}

void nova_v12_plugin_release_table(void) {
    if (g_v12_heap_table != NULL) {
        free(g_v12_heap_table);
        g_v12_heap_table = NULL;
        if (g_v12_live_tables > 0u) {
            g_v12_live_tables -= 1u;
        }
    }
}

uint32_t nova_v12_plugin_live_tables(void) {
    return g_v12_live_tables;
}

uint32_t nova_v12_plugin_negotiated_minor(void) {
    return g_v12_rt.negotiated_minor;
}

uint32_t nova_v12_plugin_telemetry_calls(void) {
    return g_v12_telemetry_calls;
}

uint32_t nova_v12_plugin_fence_calls(void) {
    return g_v12_fence_calls;
}

uint32_t nova_v12_plugin_last_fence_epoch(void) {
    return g_v12_last_fence_epoch;
}

int32_t nova_v12_plugin_entry(const NovaExtensionInitInfo* init_info) {
    NovaExtensionInitInfoV1_2 init_prefix;
    uint32_t declared_size = 0u;
    NovaGetProcAddressFn get_proc;
    NovaLanguageRegisterFn register_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    NovaTelemetryMarkV11Fn telemetry_fn;
    NovaAsyncFenceV12Fn fence_fn;
    V12Runtime saved_rt;
    V12Runtime next_rt;
    uint32_t saved_telemetry_calls;
    uint32_t saved_fence_calls;
    uint32_t saved_last_fence_epoch;
    uint32_t host_minor;
    uint32_t table_minor;
    size_t table_alloc_size;
    size_t required_table_align;
    int32_t init_telemetry_val = 0;
    int32_t emit_init_telemetry = 0;
    int32_t emit_init_fence = 0;
    int32_t status;

    if (g_v12_mode > NOVA_COMPAT_MODE_STRICT_TABLE_MINOR) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = v12_read_init_prefix(init_info, &init_prefix, &declared_size);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    get_proc = init_prefix.get_proc_address;
    report_fn = (NovaReportErrorFn)get_proc("nova_report_error_v1");
    register_fn = (NovaLanguageRegisterFn)get_proc("nova_language_register_v1");
    alloc_fn = (NovaAllocFn)get_proc("nova_alloc_v1");
    free_fn = (NovaFreeFn)get_proc("nova_free_v1");
    if (report_fn == NULL || register_fn == NULL || alloc_fn == NULL || free_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    debug_fn = (NovaDebugTraceFn)get_proc("nova_debug_trace_v1");
    telemetry_fn = (NovaTelemetryMarkV11Fn)get_proc("nova_telemetry_mark_v1_1");
    fence_fn = (NovaAsyncFenceV12Fn)get_proc("nova_async_fence_v1_2");
    host_minor = init_prefix.abi_minor;

    if (g_v12_mode == NOVA_COMPAT_MODE_STRICT_ENTRY) {
        if (host_minor < NOVA_EXT_ABI_MINOR_V1_2 || telemetry_fn == NULL || fence_fn == NULL) {
            static const char msg[] = "c99-v12 requires host ABI >= 1.2 with v1.1/v1.2 procs";
            (void)report_fn(init_prefix.library_token, msg, (uint32_t)(sizeof(msg) - 1u),
                            NOVA_EXT_ERR_ABI_MISMATCH);
            return NOVA_EXT_ERR_ABI_MISMATCH;
        }
    }

    memset(&next_rt, 0, sizeof(next_rt));
    next_rt.initialized = 1u;
    next_rt.active_instances = 0u;
    next_rt.observed_host_features =
        NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfo, host_features)
            ? init_prefix.host_features
            : 0u;
    next_rt.observed_v11_flags =
        NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_1, host_v11_flags)
            ? init_prefix.host_v11_flags
            : 0u;
    next_rt.observed_session_epoch =
        NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_2, session_epoch)
            ? init_prefix.session_epoch
            : 0u;
    next_rt.library_token = init_prefix.library_token;
    next_rt.alloc_fn = alloc_fn;
    next_rt.free_fn = free_fn;
    next_rt.report_fn = report_fn;
    next_rt.debug_fn = debug_fn;
    next_rt.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        next_rt.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }

    if (g_v12_mode == NOVA_COMPAT_MODE_STRICT_TABLE_MINOR) {
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_2;
        table_minor = NOVA_EXT_ABI_MINOR_V1_2;
        table_alloc_size = sizeof(NovaLanguageTableV1_2);
        required_table_align = V12_ALIGNOF(TableV12);
    } else if (host_minor >= NOVA_EXT_ABI_MINOR_V1_2 && telemetry_fn != NULL && fence_fn != NULL) {
        next_rt.telemetry_fn = telemetry_fn;
        next_rt.fence_fn = fence_fn;
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_2;
        next_rt.capabilities |= NOVA_LANG_CAP_V11_TELEMETRY | NOVA_LANG_CAP_V12_ASYNC_FENCE;
        emit_init_telemetry = 1;
        init_telemetry_val = 120;
        emit_init_fence = 1;
        table_minor = NOVA_EXT_ABI_MINOR_V1_2;
        table_alloc_size = sizeof(NovaLanguageTableV1_2);
        required_table_align = V12_ALIGNOF(TableV12);
    } else if (host_minor >= NOVA_EXT_ABI_MINOR_V1_1 && telemetry_fn != NULL) {
        /* Degrade cleanly from v1.2 to v1.1 on a v1.1 host. */
        next_rt.telemetry_fn = telemetry_fn;
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_1;
        next_rt.capabilities |= NOVA_LANG_CAP_V11_TELEMETRY;
        emit_init_telemetry = 1;
        init_telemetry_val = 115;
        table_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
        required_table_align = V12_ALIGNOF(TableV11);
    } else if (g_v12_mode == NOVA_COMPAT_MODE_DEGRADE_OVERSIZED_TABLE) {
        /* Downgrade abi_minor=0 while submitting v1.2 table size to verify
         * host upper-bound clamping. */
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_alloc_size = sizeof(NovaLanguageTableV1_2);
        required_table_align = V12_ALIGNOF(TableV12);
    } else {
        /* Graceful degradation to v1.0 prefix. */
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_alloc_size = sizeof(NovaLanguageTableV1);
        required_table_align = V12_ALIGNOF(TableV10);
    }

    nova_v12_plugin_release_table();
    g_v12_heap_table = malloc(table_alloc_size);
    if (g_v12_heap_table == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (g_v12_live_tables < UINT32_MAX) {
        g_v12_live_tables += 1u;
    }
    if (!v12_is_aligned(g_v12_heap_table, required_table_align)) {
        nova_v12_plugin_release_table();
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    memset(g_v12_heap_table, 0, table_alloc_size);

    saved_rt = g_v12_rt;
    saved_telemetry_calls = g_v12_telemetry_calls;
    saved_fence_calls = g_v12_fence_calls;
    saved_last_fence_epoch = g_v12_last_fence_epoch;
    g_v12_rt = next_rt;
    g_v12_telemetry_calls = 0u;
    g_v12_fence_calls = 0u;
    g_v12_last_fence_epoch = 0u;

    {
        NovaLanguageTableV1* base = (NovaLanguageTableV1*)g_v12_heap_table;
        base->struct_size = (uint32_t)table_alloc_size;
        base->abi_major = NOVA_EXT_ABI_MAJOR;
        base->abi_minor = table_minor;
        base->capabilities = next_rt.capabilities;
        base->language_name = V12_LANG_NAME;
        base->language_name_len = (uint32_t)(sizeof(V12_LANG_NAME) - 1u);
        base->extension = V12_EXT_NAME;
        base->extension_len = (uint32_t)(sizeof(V12_EXT_NAME) - 1u);
        base->user_data = &g_v12_rt;
        base->create = v12_create;
        base->destroy = v12_destroy;
        base->call = v12_call;
        base->get = v12_get;
        base->set = v12_set;
        base->snapshot = v12_snapshot;
        base->restore = v12_restore;
        if (table_alloc_size >= sizeof(NovaLanguageTableV1_1)) {
            NovaLanguageTableV1_1* ext11 = (NovaLanguageTableV1_1*)g_v12_heap_table;
            ext11->hot_reload_protocol = 12u;
            ext11->reserved_v11 = 0u;
            ext11->on_hot_reload = v12_hot_reload_hook;
        }
        if (table_alloc_size >= sizeof(NovaLanguageTableV1_2)) {
            NovaLanguageTableV1_2* ext12 = (NovaLanguageTableV1_2*)g_v12_heap_table;
            ext12->memory_budget_bytes = UINT64_C(65536);
            ext12->memory_stats = v12_memory_stats;
        }
        status = register_fn(init_prefix.library_token, base);
    }

    nova_v12_plugin_release_table();
    if (status != NOVA_EXT_OK) {
        g_v12_rt = saved_rt;
        g_v12_telemetry_calls = saved_telemetry_calls;
        g_v12_fence_calls = saved_fence_calls;
        g_v12_last_fence_epoch = saved_last_fence_epoch;
        return status;
    }

    if (g_v12_rt.debug_fn != NULL) {
        g_v12_rt.debug_fn(init_prefix.library_token, "c99-v12 init", 12u);
    }
    if (emit_init_telemetry != 0 && g_v12_rt.telemetry_fn != NULL) {
        if (g_v12_rt.telemetry_fn(init_prefix.library_token, 2u, init_telemetry_val) == NOVA_EXT_OK) {
            if (g_v12_telemetry_calls < UINT32_MAX) {
                g_v12_telemetry_calls += 1u;
            }
        }
    }
    if (emit_init_fence != 0 && g_v12_rt.fence_fn != NULL) {
        uint32_t epoch = 0u;
        if (g_v12_rt.fence_fn(init_prefix.library_token, UINT64_C(0x120001), &epoch) == NOVA_EXT_OK) {
            if (g_v12_fence_calls < UINT32_MAX) {
                g_v12_fence_calls += 1u;
            }
            g_v12_last_fence_epoch = epoch;
        }
    }
    return NOVA_EXT_OK;
}
