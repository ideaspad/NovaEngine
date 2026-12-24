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
#define V11_SNAP_SIZE 12u

typedef struct V11Runtime {
    uint32_t initialized;
    uint32_t active_instances;
    uint32_t observed_host_features;
    uint32_t observed_v11_flags;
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

/* Portable strict ISO C99 alignment probes and compile-time checks. */
#define V11_JOIN2(a, b) a##b
#define V11_JOIN(a, b) V11_JOIN2(a, b)
#define V11_STATIC_ASSERT(cond, label) \
    typedef char V11_JOIN(v11_static_assert_, label)[(cond) ? 1 : -1]
#define V11_DEFINE_ALIGN_PROBE(type, tag) \
    typedef struct V11_JOIN(V11AlignProbe_, tag) { \
        char pad; \
        type value; \
    } V11_JOIN(V11AlignProbe_, tag)
#define V11_ALIGNOF(tag) offsetof(V11_JOIN(V11AlignProbe_, tag), value)
#define V11_IS_POW2(val) ((val) != 0u && (((val) & ((val) - 1u)) == 0u))

V11_DEFINE_ALIGN_PROBE(NovaExtensionInitInfo, InitV10);
V11_DEFINE_ALIGN_PROBE(NovaExtensionInitInfoV1_1, InitV11);
V11_DEFINE_ALIGN_PROBE(NovaLanguageTableV1, TableV10);
V11_DEFINE_ALIGN_PROBE(NovaLanguageTableV1_1, TableV11);
V11_DEFINE_ALIGN_PROBE(V11Runtime, Runtime);
V11_DEFINE_ALIGN_PROBE(V11State, State);
V11_DEFINE_ALIGN_PROBE(NovaValue, Value);
V11_DEFINE_ALIGN_PROBE(uint32_t, U32);
V11_DEFINE_ALIGN_PROBE(int64_t, I64);

V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(InitV10)), init_v10_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(InitV11)), init_v11_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(TableV10)), table_v10_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(TableV11)), table_v11_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(Runtime)), runtime_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(State)), state_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(Value)), value_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(U32)), u32_align_pow2);
V11_STATIC_ASSERT(V11_IS_POW2(V11_ALIGNOF(I64)), i64_align_pow2);
V11_STATIC_ASSERT(V11_ALIGNOF(State) >= 8u && V11_ALIGNOF(State) <= 65536u, state_align_bounds);
V11_STATIC_ASSERT(sizeof(V11State) <= UINT32_MAX, state_size_u32);
V11_STATIC_ASSERT(sizeof(NovaLanguageTableV1) < sizeof(NovaLanguageTableV1_1) &&
                  sizeof(NovaLanguageTableV1_1) <= UINT32_MAX,
                  table_sizes_valid);
V11_STATIC_ASSERT(sizeof(V11_LANG_NAME) - 1u <= NOVA_EXT_MAX_LANGUAGE_NAME, lang_name_bounds);
V11_STATIC_ASSERT(sizeof(V11_EXT_NAME) - 1u <= NOVA_EXT_MAX_EXTENSION_LENGTH, ext_name_bounds);

static V11Runtime g_v11_rt;
static uint32_t g_v11_mode = NOVA_COMPAT_MODE_DEGRADE;
static void* g_v11_heap_table = NULL;
static uint32_t g_v11_live_tables = 0u;
static uint32_t g_v11_telemetry_calls = 0u;

static int32_t v11_is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && (((uintptr_t)ptr) & ((uintptr_t)align - (uintptr_t)1u)) == (uintptr_t)0u) ? 1 : 0;
}

static int32_t v11_add_i64_checked(int64_t left, int64_t right, int64_t* out_sum) {
    if (out_sum == NULL) {
        return 0;
    }
    if ((right > 0 && left > INT64_MAX - right) || (right < 0 && left < INT64_MIN - right)) {
        return 0;
    }
    *out_sum = left + right;
    return 1;
}

static int32_t v11_mul_i64_nonneg_checked(int64_t left, int64_t right, int64_t* out_prod) {
    if (out_prod == NULL || left < 0 || right < 0) {
        return 0;
    }
    if (right != 0 && left > INT64_MAX / right) {
        return 0;
    }
    *out_prod = left * right;
    return 1;
}

static int32_t v11_str_eq(const char* ptr, uint32_t len, const char* lit) {
    size_t n = strlen(lit);
    if (ptr == NULL || (size_t)len != n) {
        return 0;
    }
    return memcmp(ptr, lit, n) == 0 ? 1 : 0;
}

static void v11_write_u32le(uint8_t* dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void v11_write_u64le(uint8_t* dst, uint64_t v) {
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        dst[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
    }
}

static uint32_t v11_read_u32le(const uint8_t* src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint64_t v11_read_u64le(const uint8_t* src) {
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static int32_t v11_read_init_prefix(const NovaExtensionInitInfo* init_info,
                                    NovaExtensionInitInfoV1_1* out_prefix,
                                    uint32_t* out_declared_size) {
    uint32_t declared_size = 0u;
    size_t copy_size;

    if (init_info == NULL || out_prefix == NULL || out_declared_size == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (!v11_is_aligned(init_info, V11_ALIGNOF(InitV10))) {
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
    if (out_prefix->abi_minor >= NOVA_EXT_ABI_MINOR_V1_1) {
        if (!v11_is_aligned(init_info, V11_ALIGNOF(InitV11))) {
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
    *out_declared_size = declared_size;
    return NOVA_EXT_OK;
}

static void* v11_create(void* user_data) {
    V11Runtime* rt;
    void* mem = NULL;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime))) {
        return NULL;
    }
    rt = (V11Runtime*)user_data;
    if (rt->initialized == 0u || rt->alloc_fn == NULL || rt->free_fn == NULL ||
        rt->library_token == NULL || rt->active_instances == UINT32_MAX) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, V11_OWNER_DOMAIN, (uint32_t)sizeof(V11State),
                     (uint32_t)V11_ALIGNOF(State), &mem) != NOVA_EXT_OK) {
        return NULL;
    }
    if (!v11_is_aligned(mem, V11_ALIGNOF(State))) {
        if (mem != NULL) {
            (void)rt->free_fn(rt->library_token, V11_OWNER_DOMAIN, mem);
        }
        return NULL;
    }
    st = (V11State*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V11_STATE_MAGIC;
    st->score = 11;
    rt->active_instances += 1u;
    return st;
}

static void v11_destroy(void* instance, void* user_data) {
    V11Runtime* rt;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State))) {
        return;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || rt->free_fn == NULL || rt->library_token == NULL ||
        st->magic != V11_STATE_MAGIC) {
        return;
    }
    memset(st, 0, sizeof(*st));
    if (rt->active_instances > 0u) {
        rt->active_instances -= 1u;
    }
    (void)rt->free_fn(rt->library_token, V11_OWNER_DOMAIN, instance);
}

static int32_t v11_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                        const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V11Runtime* rt;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State)) ||
        !v11_is_aligned(out_result, V11_ALIGNOF(Value)) ||
        method_name == NULL || method_len == 0u ||
        (arg_count > 0u && !v11_is_aligned(args, V11_ALIGNOF(Value)))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || st->magic != V11_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v11_str_eq(method_name, method_len, "add_score") != 0) {
        int64_t next_score = 0;
        if (arg_count != 1u || NovaValue_IsWellFormed(&args[0]) == 0u ||
            args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (v11_add_i64_checked(st->score, args[0].int_value, &next_score) == 0) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = next_score;
        if (rt->telemetry_fn != NULL) {
            if (rt->telemetry_fn(rt->library_token, 11u, args[0].int_value) == NOVA_EXT_OK) {
                if (g_v11_telemetry_calls < UINT32_MAX) {
                    g_v11_telemetry_calls += 1u;
                }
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
    V11Runtime* rt;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State)) ||
        !v11_is_aligned(out_value, V11_ALIGNOF(Value)) ||
        prop == NULL || prop_len == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || st->magic != V11_STATE_MAGIC) {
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
    V11Runtime* rt;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State)) ||
        !v11_is_aligned(value, V11_ALIGNOF(Value)) ||
        prop == NULL || prop_len == 0u || NovaValue_IsWellFormed(value) == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || st->magic != V11_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v11_str_eq(prop, prop_len, "score") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v11_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                            uint32_t* out_written) {
    V11Runtime* rt;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State)) ||
        (out_written != NULL && !v11_is_aligned(out_written, V11_ALIGNOF(U32)))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || st->magic != V11_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if ((out_bytes == NULL && out_written == NULL) || (out_bytes == NULL && out_capacity != 0u)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_written != NULL) {
        *out_written = V11_SNAP_SIZE;
    }
    if (out_bytes == NULL || out_capacity < V11_SNAP_SIZE) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    v11_write_u32le(out_bytes, V11_SNAP_MAGIC);
    v11_write_u64le(out_bytes + 4u, (uint64_t)st->score);
    return NOVA_EXT_OK;
}

static int32_t v11_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V11Runtime* rt;
    V11State* st;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State)) ||
        bytes == NULL || byte_count != V11_SNAP_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || st->magic != V11_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (v11_read_u32le(bytes) != V11_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    st->score = (int64_t)v11_read_u64le(bytes + 4u);
    return NOVA_EXT_OK;
}

static int32_t v11_hot_reload_hook(void* instance, void* user_data, uint32_t generation, int64_t* out_delta) {
    V11Runtime* rt;
    V11State* st;
    int64_t gen_scaled = 0;
    int64_t next_delta = 0;
    uint32_t next_count;
    if (!v11_is_aligned(user_data, V11_ALIGNOF(Runtime)) ||
        !v11_is_aligned(instance, V11_ALIGNOF(State)) ||
        !v11_is_aligned(out_delta, V11_ALIGNOF(I64))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V11Runtime*)user_data;
    st = (V11State*)instance;
    if (rt->initialized == 0u || st->magic != V11_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (st->hot_reload_count == UINT32_MAX) {
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    next_count = st->hot_reload_count + 1u;
    if (v11_mul_i64_nonneg_checked((int64_t)generation, 100, &gen_scaled) == 0 ||
        v11_add_i64_checked(gen_scaled, (int64_t)next_count, &next_delta) == 0) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    st->hot_reload_count = next_count;
    *out_delta = next_delta;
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
    NovaExtensionInitInfoV1_1 init_prefix;
    uint32_t declared_size = 0u;
    NovaGetProcAddressFn get_proc;
    NovaLanguageRegisterFn register_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    NovaTelemetryMarkV11Fn telemetry_fn;
    V11Runtime saved_rt;
    V11Runtime next_rt;
    uint32_t saved_telemetry_calls;
    uint32_t host_minor;
    uint32_t table_minor;
    size_t table_alloc_size;
    size_t required_table_align;
    int32_t emit_init_telemetry = 0;
    int32_t status;

    if (g_v11_mode > NOVA_COMPAT_MODE_STRICT_TABLE_MINOR) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = v11_read_init_prefix(init_info, &init_prefix, &declared_size);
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
    host_minor = init_prefix.abi_minor;

    if (g_v11_mode == NOVA_COMPAT_MODE_STRICT_ENTRY) {
        if (host_minor < NOVA_EXT_ABI_MINOR_V1_1 || telemetry_fn == NULL) {
            static const char msg[] = "c99-v11 requires host ABI >= 1.1 and nova_telemetry_mark_v1_1";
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
    next_rt.library_token = init_prefix.library_token;
    next_rt.alloc_fn = alloc_fn;
    next_rt.free_fn = free_fn;
    next_rt.report_fn = report_fn;
    next_rt.debug_fn = debug_fn;
    next_rt.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        next_rt.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }

    if (host_minor >= NOVA_EXT_ABI_MINOR_V1_1 && telemetry_fn != NULL) {
        next_rt.telemetry_fn = telemetry_fn;
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_1;
        next_rt.capabilities |= NOVA_LANG_CAP_V11_TELEMETRY;
        emit_init_telemetry = 1;
        table_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
        required_table_align = V11_ALIGNOF(TableV11);
    } else if (g_v11_mode == NOVA_COMPAT_MODE_STRICT_TABLE_MINOR) {
        /* Intentionally submit abi_minor=1 without downgrading so the v1.0 host
         * must reject it with NOVA_EXT_ERR_ABI_MISMATCH. */
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_minor = NOVA_EXT_ABI_MINOR_V1_1;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
        required_table_align = V11_ALIGNOF(TableV11);
    } else if (g_v11_mode == NOVA_COMPAT_MODE_DEGRADE_OVERSIZED_TABLE) {
        /* Downgrade abi_minor=0 while submitting a v1.1-sized table to exercise
         * host upper-bound clamping min(table->struct_size, sizeof(slot->table)). */
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_alloc_size = sizeof(NovaLanguageTableV1_1);
        required_table_align = V11_ALIGNOF(TableV11);
    } else {
        /* Graceful degradation to v1.0 prefix. */
        next_rt.negotiated_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_minor = NOVA_EXT_ABI_MINOR_V1_0;
        table_alloc_size = sizeof(NovaLanguageTableV1);
        required_table_align = V11_ALIGNOF(TableV10);
    }

    nova_v11_plugin_release_table();
    g_v11_heap_table = malloc(table_alloc_size);
    if (g_v11_heap_table == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (g_v11_live_tables < UINT32_MAX) {
        g_v11_live_tables += 1u;
    }
    if (!v11_is_aligned(g_v11_heap_table, required_table_align)) {
        nova_v11_plugin_release_table();
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    memset(g_v11_heap_table, 0, table_alloc_size);

    saved_rt = g_v11_rt;
    saved_telemetry_calls = g_v11_telemetry_calls;
    g_v11_rt = next_rt;
    g_v11_telemetry_calls = 0u;

    {
        NovaLanguageTableV1* base = (NovaLanguageTableV1*)g_v11_heap_table;
        base->struct_size = (uint32_t)table_alloc_size;
        base->abi_major = NOVA_EXT_ABI_MAJOR;
        base->abi_minor = table_minor;
        base->capabilities = next_rt.capabilities;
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
        status = register_fn(init_prefix.library_token, base);
    }

    nova_v11_plugin_release_table();
    if (status != NOVA_EXT_OK) {
        g_v11_rt = saved_rt;
        g_v11_telemetry_calls = saved_telemetry_calls;
        return status;
    }

    if (g_v11_rt.debug_fn != NULL) {
        g_v11_rt.debug_fn(init_prefix.library_token, "c99-v11 init", 12u);
    }
    if (emit_init_telemetry != 0 && g_v11_rt.telemetry_fn != NULL) {
        if (g_v11_rt.telemetry_fn(init_prefix.library_token, 1u, 110) == NOVA_EXT_OK) {
            if (g_v11_telemetry_calls < UINT32_MAX) {
                g_v11_telemetry_calls += 1u;
            }
        }
    }
    return NOVA_EXT_OK;
}
