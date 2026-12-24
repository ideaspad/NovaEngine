/* Pure C99 v1.0 plugin compiled ONLY against engine/extension/nova_extension_api.h.
 * Allocates its NovaLanguageTableV1 via exact-size malloc(sizeof(NovaLanguageTableV1))
 * so any over-read by a v1.1/v1.2 host immediately trips ASan heap-buffer-overflow. */

#include "nova_extension_api.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define V10_HEAP_LANG_NAME "c99-v10-heap"
#define V10_HEAP_EXT_NAME "v10"
#define V10_HEAP_OWNER_DOMAIN 3u
#define V10_STATE_MAGIC UINT64_C(0x5631304845415031)
#define V10_SNAP_MAGIC UINT32_C(0x56313053)
#define V10_SNAP_SIZE 20u

typedef struct V10HeapRuntime {
    uint32_t initialized;
    uint32_t active_instances;
    uint32_t observed_abi_minor;
    uint32_t observed_host_features;
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    uint32_t capabilities;
} V10HeapRuntime;

typedef struct V10HeapState {
    uint64_t magic;
    int64_t score;
    int64_t calls;
} V10HeapState;

/* Portable strict ISO C99 alignment probes and compile-time checks. */
#define V10_JOIN2(a, b) a##b
#define V10_JOIN(a, b) V10_JOIN2(a, b)
#define V10_STATIC_ASSERT(cond, label) \
    typedef char V10_JOIN(v10_static_assert_, label)[(cond) ? 1 : -1]
#define V10_DEFINE_ALIGN_PROBE(type, tag) \
    typedef struct V10_JOIN(V10AlignProbe_, tag) { \
        char pad; \
        type value; \
    } V10_JOIN(V10AlignProbe_, tag)
#define V10_ALIGNOF(tag) offsetof(V10_JOIN(V10AlignProbe_, tag), value)
#define V10_IS_POW2(val) ((val) != 0u && (((val) & ((val) - 1u)) == 0u))

V10_DEFINE_ALIGN_PROBE(NovaExtensionInitInfo, InitInfo);
V10_DEFINE_ALIGN_PROBE(NovaLanguageTableV1, TableV1);
V10_DEFINE_ALIGN_PROBE(V10HeapRuntime, Runtime);
V10_DEFINE_ALIGN_PROBE(V10HeapState, State);
V10_DEFINE_ALIGN_PROBE(NovaValue, Value);
V10_DEFINE_ALIGN_PROBE(uint32_t, U32);

V10_STATIC_ASSERT(V10_IS_POW2(V10_ALIGNOF(InitInfo)), init_align_pow2);
V10_STATIC_ASSERT(V10_IS_POW2(V10_ALIGNOF(TableV1)), table_align_pow2);
V10_STATIC_ASSERT(V10_IS_POW2(V10_ALIGNOF(Runtime)), runtime_align_pow2);
V10_STATIC_ASSERT(V10_IS_POW2(V10_ALIGNOF(State)), state_align_pow2);
V10_STATIC_ASSERT(V10_IS_POW2(V10_ALIGNOF(Value)), value_align_pow2);
V10_STATIC_ASSERT(V10_IS_POW2(V10_ALIGNOF(U32)), u32_align_pow2);
V10_STATIC_ASSERT(V10_ALIGNOF(State) >= 8u && V10_ALIGNOF(State) <= 65536u, state_align_bounds);
V10_STATIC_ASSERT(sizeof(V10HeapState) <= UINT32_MAX, state_size_u32);
V10_STATIC_ASSERT(sizeof(NovaLanguageTableV1) <= UINT32_MAX, table_size_u32);
V10_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                  NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo),
                  init_req_bounds);
V10_STATIC_ASSERT(sizeof(V10_HEAP_LANG_NAME) - 1u <= NOVA_EXT_MAX_LANGUAGE_NAME, lang_name_bounds);
V10_STATIC_ASSERT(sizeof(V10_HEAP_EXT_NAME) - 1u <= NOVA_EXT_MAX_EXTENSION_LENGTH, ext_name_bounds);

/* Exported entrypoints (prototyped here since this TU includes only v1.0 header). */
int32_t nova_v10_heap_plugin_entry(const NovaExtensionInitInfo* init_info);
void nova_v10_heap_plugin_release_table(void);
uint32_t nova_v10_heap_plugin_live_tables(void);

static V10HeapRuntime g_v10_runtime;
static NovaLanguageTableV1* g_v10_heap_table = NULL;
static uint32_t g_v10_live_tables = 0u;

static int32_t v10_is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && (((uintptr_t)ptr) & ((uintptr_t)align - (uintptr_t)1u)) == (uintptr_t)0u) ? 1 : 0;
}

static int32_t v10_add_i64_checked(int64_t left, int64_t right, int64_t* out_sum) {
    if (out_sum == NULL) {
        return 0;
    }
    if ((right > 0 && left > INT64_MAX - right) || (right < 0 && left < INT64_MIN - right)) {
        return 0;
    }
    *out_sum = left + right;
    return 1;
}

static int32_t str_eq(const char* ptr, uint32_t len, const char* literal) {
    size_t n = strlen(literal);
    if (ptr == NULL || (size_t)len != n) {
        return 0;
    }
    return memcmp(ptr, literal, n) == 0 ? 1 : 0;
}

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
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint64_t read_u64le(const uint8_t* src) {
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        v |= ((uint64_t)src[i]) << (i * 8u);
    }
    return v;
}

static int32_t v10_read_init_prefix(const NovaExtensionInitInfo* init_info,
                                    NovaExtensionInitInfo* out_prefix,
                                    uint32_t* out_declared_size) {
    uint32_t declared_size = 0u;
    size_t copy_size;

    if (init_info == NULL || out_prefix == NULL || out_declared_size == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (!v10_is_aligned(init_info, V10_ALIGNOF(InitInfo))) {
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
    if (out_prefix->get_proc_address == NULL || out_prefix->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfo, reserved0) &&
        out_prefix->reserved0 != 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *out_declared_size = declared_size;
    return NOVA_EXT_OK;
}

static void* v10_create(void* user_data) {
    V10HeapRuntime* rt;
    void* mem = NULL;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime))) {
        return NULL;
    }
    rt = (V10HeapRuntime*)user_data;
    if (rt->initialized == 0u || rt->alloc_fn == NULL || rt->free_fn == NULL ||
        rt->library_token == NULL || rt->active_instances == UINT32_MAX) {
        return NULL;
    }
    if (rt->alloc_fn(rt->library_token, V10_HEAP_OWNER_DOMAIN, (uint32_t)sizeof(V10HeapState),
                     (uint32_t)V10_ALIGNOF(State), &mem) != NOVA_EXT_OK) {
        return NULL;
    }
    if (!v10_is_aligned(mem, V10_ALIGNOF(State))) {
        if (mem != NULL) {
            (void)rt->free_fn(rt->library_token, V10_HEAP_OWNER_DOMAIN, mem);
        }
        return NULL;
    }
    st = (V10HeapState*)mem;
    memset(st, 0, sizeof(*st));
    st->magic = V10_STATE_MAGIC;
    st->score = 7;
    st->calls = 0;
    rt->active_instances += 1u;
    return st;
}

static void v10_destroy(void* instance, void* user_data) {
    V10HeapRuntime* rt;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime)) ||
        !v10_is_aligned(instance, V10_ALIGNOF(State))) {
        return;
    }
    rt = (V10HeapRuntime*)user_data;
    st = (V10HeapState*)instance;
    if (rt->initialized == 0u || rt->free_fn == NULL || rt->library_token == NULL ||
        st->magic != V10_STATE_MAGIC) {
        return;
    }
    memset(st, 0, sizeof(*st));
    if (rt->active_instances > 0u) {
        rt->active_instances -= 1u;
    }
    (void)rt->free_fn(rt->library_token, V10_HEAP_OWNER_DOMAIN, instance);
}

static int32_t v10_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                        const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    V10HeapRuntime* rt;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime)) ||
        !v10_is_aligned(instance, V10_ALIGNOF(State)) ||
        !v10_is_aligned(out_result, V10_ALIGNOF(Value)) ||
        method_name == NULL || method_len == 0u ||
        (arg_count > 0u && !v10_is_aligned(args, V10_ALIGNOF(Value)))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V10HeapRuntime*)user_data;
    st = (V10HeapState*)instance;
    if (rt->initialized == 0u || st->magic != V10_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (str_eq(method_name, method_len, "add_score") != 0) {
        int64_t next_score = 0;
        if (arg_count != 1u || NovaValue_IsWellFormed(&args[0]) == 0u ||
            args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (st->calls == INT64_MAX) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        if (v10_add_i64_checked(st->score, args[0].int_value, &next_score) == 0) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = next_score;
        st->calls += 1;
        memset(out_result, 0, sizeof(*out_result));
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v10_get(void* instance, void* user_data, const char* prop, uint32_t prop_len, NovaValue* out_value) {
    V10HeapRuntime* rt;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime)) ||
        !v10_is_aligned(instance, V10_ALIGNOF(State)) ||
        !v10_is_aligned(out_value, V10_ALIGNOF(Value)) ||
        prop == NULL || prop_len == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V10HeapRuntime*)user_data;
    st = (V10HeapState*)instance;
    if (rt->initialized == 0u || st->magic != V10_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_value, 0, sizeof(*out_value));
    if (str_eq(prop, prop_len, "score") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->score;
        return NOVA_EXT_OK;
    }
    if (str_eq(prop, prop_len, "calls") != 0) {
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->calls;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v10_set(void* instance, void* user_data, const char* prop, uint32_t prop_len,
                       const NovaValue* value) {
    V10HeapRuntime* rt;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime)) ||
        !v10_is_aligned(instance, V10_ALIGNOF(State)) ||
        !v10_is_aligned(value, V10_ALIGNOF(Value)) ||
        prop == NULL || prop_len == 0u || NovaValue_IsWellFormed(value) == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V10HeapRuntime*)user_data;
    st = (V10HeapState*)instance;
    if (rt->initialized == 0u || st->magic != V10_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (str_eq(prop, prop_len, "score") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t v10_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                            uint32_t* out_written) {
    V10HeapRuntime* rt;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime)) ||
        !v10_is_aligned(instance, V10_ALIGNOF(State)) ||
        (out_written != NULL && !v10_is_aligned(out_written, V10_ALIGNOF(U32)))) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V10HeapRuntime*)user_data;
    st = (V10HeapState*)instance;
    if (rt->initialized == 0u || st->magic != V10_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if ((out_bytes == NULL && out_written == NULL) || (out_bytes == NULL && out_capacity != 0u)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_written != NULL) {
        *out_written = V10_SNAP_SIZE;
    }
    if (out_bytes == NULL || out_capacity < V10_SNAP_SIZE) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, V10_SNAP_MAGIC);
    write_u64le(out_bytes + 4u, (uint64_t)st->score);
    write_u64le(out_bytes + 12u, (uint64_t)st->calls);
    return NOVA_EXT_OK;
}

static int32_t v10_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    V10HeapRuntime* rt;
    V10HeapState* st;
    if (!v10_is_aligned(user_data, V10_ALIGNOF(Runtime)) ||
        !v10_is_aligned(instance, V10_ALIGNOF(State)) ||
        bytes == NULL || byte_count != V10_SNAP_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    rt = (V10HeapRuntime*)user_data;
    st = (V10HeapState*)instance;
    if (rt->initialized == 0u || st->magic != V10_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (read_u32le(bytes) != V10_SNAP_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    st->score = (int64_t)read_u64le(bytes + 4u);
    st->calls = (int64_t)read_u64le(bytes + 12u);
    return NOVA_EXT_OK;
}

void nova_v10_heap_plugin_release_table(void) {
    if (g_v10_heap_table != NULL) {
        free(g_v10_heap_table);
        g_v10_heap_table = NULL;
        if (g_v10_live_tables > 0u) {
            g_v10_live_tables -= 1u;
        }
    }
}

uint32_t nova_v10_heap_plugin_live_tables(void) {
    return g_v10_live_tables;
}

int32_t nova_v10_heap_plugin_entry(const NovaExtensionInitInfo* init_info) {
    NovaExtensionInitInfo init_prefix;
    uint32_t declared_size = 0u;
    NovaGetProcAddressFn get_proc;
    NovaLanguageRegisterFn register_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_fn;
    V10HeapRuntime saved_rt;
    V10HeapRuntime next_rt;
    NovaLanguageTableV1* table;
    int32_t status;

    status = v10_read_init_prefix(init_info, &init_prefix, &declared_size);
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

    memset(&next_rt, 0, sizeof(next_rt));
    next_rt.initialized = 1u;
    next_rt.active_instances = 0u;
    next_rt.observed_abi_minor = init_prefix.abi_minor;
    next_rt.observed_host_features =
        NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfo, host_features)
            ? init_prefix.host_features
            : 0u;
    next_rt.library_token = init_prefix.library_token;
    next_rt.alloc_fn = alloc_fn;
    next_rt.free_fn = free_fn;
    next_rt.report_fn = report_fn;
    next_rt.debug_fn = debug_fn;
    next_rt.capabilities = NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        next_rt.capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }

    nova_v10_heap_plugin_release_table();
    table = (NovaLanguageTableV1*)malloc(sizeof(NovaLanguageTableV1));
    if (table == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    g_v10_heap_table = table;
    if (g_v10_live_tables < UINT32_MAX) {
        g_v10_live_tables += 1u;
    }
    if (!v10_is_aligned(table, V10_ALIGNOF(TableV1))) {
        nova_v10_heap_plugin_release_table();
        return NOVA_EXT_ERR_INVALID_STATE;
    }

    memset(table, 0, sizeof(*table));
    table->struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table->abi_major = NOVA_EXT_ABI_MAJOR;
    table->abi_minor = NOVA_EXT_ABI_MINOR;
    table->capabilities = next_rt.capabilities;
    table->language_name = V10_HEAP_LANG_NAME;
    table->language_name_len = (uint32_t)(sizeof(V10_HEAP_LANG_NAME) - 1u);
    table->extension = V10_HEAP_EXT_NAME;
    table->extension_len = (uint32_t)(sizeof(V10_HEAP_EXT_NAME) - 1u);
    table->user_data = &g_v10_runtime;
    table->create = v10_create;
    table->destroy = v10_destroy;
    table->call = v10_call;
    table->get = v10_get;
    table->set = v10_set;
    table->snapshot = v10_snapshot;
    table->restore = v10_restore;

    /* Validate-then-commit: restore prior runtime if host registration fails,
     * and immediately free the heap table so zero leaks occur on any path. */
    saved_rt = g_v10_runtime;
    g_v10_runtime = next_rt;
    status = register_fn(init_prefix.library_token, table);
    nova_v10_heap_plugin_release_table();
    if (status != NOVA_EXT_OK) {
        g_v10_runtime = saved_rt;
        return status;
    }
    if (g_v10_runtime.debug_fn != NULL) {
        g_v10_runtime.debug_fn(init_prefix.library_token, "v10-heap init", 13u);
    }
    return NOVA_EXT_OK;
}
