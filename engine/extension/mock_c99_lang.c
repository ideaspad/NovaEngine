#include "mock_c99_lang.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MOCK_STATE_MAGIC UINT64_C(0x4D4F434B39393031)
#define MOCK_SNAPSHOT_MAGIC UINT32_C(0x4E4D4B31)
#define MOCK_SNAPSHOT_VERSION 1u
#define MOCK_SNAPSHOT_FIXED_SIZE 28u
#define MOCK_NAME_CAPACITY 32u

typedef struct MockRuntime {
    void* library_token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaValueCloneFn clone_fn;
    NovaValueReleaseFn release_fn;
    NovaReportErrorFn report_fn;
    NovaDebugTraceFn debug_trace_fn;
    uint32_t capabilities;
} MockRuntime;

typedef struct MockState {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    uint32_t name_length;
    uint32_t reserved;
    char name[MOCK_NAME_CAPACITY];
} MockState;

static MockRuntime g_mock_runtime;
static NovaLanguageTableV1 g_mock_table;

static void write_u32le(uint8_t* destination, uint32_t value) {
    destination[0] = (uint8_t)(value & 0xFFu);
    destination[1] = (uint8_t)((value >> 8) & 0xFFu);
    destination[2] = (uint8_t)((value >> 16) & 0xFFu);
    destination[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void write_u64le(uint8_t* destination, uint64_t value) {
    uint32_t index;
    for (index = 0; index < 8u; ++index) {
        destination[index] = (uint8_t)((value >> (index * 8u)) & 0xFFu);
    }
}

static uint32_t read_u32le(const uint8_t* source) {
    return (uint32_t)source[0] | ((uint32_t)source[1] << 8) | ((uint32_t)source[2] << 16) |
           ((uint32_t)source[3] << 24);
}

static uint64_t read_u64le(const uint8_t* source) {
    uint64_t value = 0;
    uint32_t index;
    for (index = 0; index < 8u; ++index) {
        value |= ((uint64_t)source[index]) << (index * 8u);
    }
    return value;
}

static int32_t report_missing_proc(NovaReportErrorFn report_fn, void* token, const char* name) {
    static const char prefix[] = "missing host proc: ";
    char message[128];
    size_t prefix_len = sizeof(prefix) - 1u;
    size_t name_len = strlen(name);
    size_t total;
    if (name_len > sizeof(message) - prefix_len - 1u) {
        name_len = sizeof(message) - prefix_len - 1u;
    }
    memcpy(message, prefix, prefix_len);
    memcpy(message + prefix_len, name, name_len);
    total = prefix_len + name_len;
    message[total] = '\0';
    if (report_fn != NULL) {
        (void)report_fn(token, message, (uint32_t)total, NOVA_EXT_ERR_MISSING_SYMBOL);
    }
    return NOVA_EXT_ERR_MISSING_SYMBOL;
}

static int32_t name_equals(const char* left, uint32_t left_length, const char* right) {
    size_t right_length = strlen(right);
    if (left == NULL || left_length != (uint32_t)right_length) {
        return 0;
    }
    return memcmp(left, right, right_length) == 0 ? 1 : 0;
}

static void write_nil(NovaValue* value) {
    if (value != NULL) {
        memset(value, 0, sizeof(*value));
        value->kind = NOVA_VALUE_KIND_NIL;
    }
}

static void write_int64(NovaValue* value, int64_t integer) {
    memset(value, 0, sizeof(*value));
    value->kind = NOVA_VALUE_KIND_INT64;
    value->int_value = integer;
}

static void* mock_create(void* user_data) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    void* memory = NULL;
    MockState* state;
    if (runtime == NULL || runtime->alloc_fn == NULL || runtime->library_token == NULL) {
        return NULL;
    }
    if (runtime->alloc_fn(runtime->library_token, NOVA_MOCK_OWNER_DOMAIN, (uint32_t)sizeof(MockState), 8u,
                          &memory) != NOVA_EXT_OK) {
        return NULL;
    }
    if (memory == NULL) {
        return NULL;
    }
    state = (MockState*)memory;
    memset(state, 0, sizeof(*state));
    state->magic = MOCK_STATE_MAGIC;
    state->score = 0;
    state->counter = 0;
    state->name_length = 8u;
    memcpy(state->name, "c99-mock", 8u);
    return state;
}

static void mock_destroy(void* instance, void* user_data) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockState* state = (MockState*)instance;
    if (runtime == NULL || runtime->free_fn == NULL || state == NULL) {
        return;
    }
    if (state->magic != MOCK_STATE_MAGIC) {
        return;
    }
    state->magic = 0;
    (void)runtime->free_fn(runtime->library_token, NOVA_MOCK_OWNER_DOMAIN, instance);
}

static int32_t mock_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                         const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockState* state = (MockState*)instance;
    if (runtime == NULL || state == NULL || state->magic != MOCK_STATE_MAGIC || method_name == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_equals(method_name, method_len, "add_score") != 0) {
        int64_t updated;
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64 || out_result == NULL) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (state->counter == INT64_MAX) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        updated = (int64_t)((uint64_t)state->score + (uint64_t)args[0].int_value);
        state->score = updated;
        state->counter += 1;
        write_int64(out_result, updated);
        return NOVA_EXT_OK;
    }
    if (name_equals(method_name, method_len, "get_score") != 0) {
        if (arg_count != 0u || out_result == NULL) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        write_int64(out_result, state->score);
        return NOVA_EXT_OK;
    }
    if (name_equals(method_name, method_len, "reset") != 0) {
        if (arg_count != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->score = 0;
        state->counter = 0;
        write_nil(out_result);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t mock_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                        NovaValue* out_value) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockState* state = (MockState*)instance;
    if (runtime == NULL || state == NULL || state->magic != MOCK_STATE_MAGIC || property_name == NULL ||
        out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_equals(property_name, property_len, "score") != 0) {
        write_int64(out_value, state->score);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "counter") != 0) {
        write_int64(out_value, state->counter);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "name") != 0) {
        memset(out_value, 0, sizeof(*out_value));
        out_value->kind = NOVA_VALUE_KIND_STRING;
        out_value->string_data = state->name;
        out_value->string_length = state->name_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t mock_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                        const NovaValue* value) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockState* state = (MockState*)instance;
    if (runtime == NULL || state == NULL || state->magic != MOCK_STATE_MAGIC || property_name == NULL ||
        value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_equals(property_name, property_len, "score") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->score = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "counter") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->counter = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "name") != 0) {
        if (value->kind != NOVA_VALUE_KIND_STRING || value->string_length > MOCK_NAME_CAPACITY ||
            (value->string_length > 0u && value->string_data == NULL)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (value->string_length > 0u) {
            memmove(state->name, value->string_data, value->string_length);
        }
        if (value->string_length < MOCK_NAME_CAPACITY) {
            memset(state->name + value->string_length, 0, MOCK_NAME_CAPACITY - value->string_length);
        }
        state->name_length = value->string_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t mock_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                             uint32_t* out_written) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockState* state = (MockState*)instance;
    uint32_t needed;
    if (runtime == NULL || state == NULL || state->magic != MOCK_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_bytes == NULL && out_written == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    needed = MOCK_SNAPSHOT_FIXED_SIZE + state->name_length;
    if (out_written != NULL) {
        *out_written = needed;
    }
    if (out_bytes == NULL || out_capacity < needed) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, MOCK_SNAPSHOT_MAGIC);
    write_u32le(out_bytes + 4u, MOCK_SNAPSHOT_VERSION);
    write_u64le(out_bytes + 8u, (uint64_t)state->score);
    write_u64le(out_bytes + 16u, (uint64_t)state->counter);
    write_u32le(out_bytes + 24u, state->name_length);
    if (state->name_length > 0u) {
        memcpy(out_bytes + MOCK_SNAPSHOT_FIXED_SIZE, state->name, state->name_length);
    }
    return NOVA_EXT_OK;
}

static int32_t mock_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockState* state = (MockState*)instance;
    uint32_t magic;
    uint32_t version;
    int64_t score;
    int64_t counter;
    uint32_t name_length;
    if (runtime == NULL || state == NULL || state->magic != MOCK_STATE_MAGIC || bytes == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (byte_count < MOCK_SNAPSHOT_FIXED_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = read_u32le(bytes);
    version = read_u32le(bytes + 4u);
    if (magic != MOCK_SNAPSHOT_MAGIC || version != MOCK_SNAPSHOT_VERSION) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    score = (int64_t)read_u64le(bytes + 8u);
    counter = (int64_t)read_u64le(bytes + 16u);
    name_length = read_u32le(bytes + 24u);
    if (name_length > MOCK_NAME_CAPACITY || byte_count != MOCK_SNAPSHOT_FIXED_SIZE + name_length) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    state->score = score;
    state->counter = counter;
    state->name_length = name_length;
    if (name_length > 0u) {
        memcpy(state->name, bytes + MOCK_SNAPSHOT_FIXED_SIZE, name_length);
    }
    if (name_length < MOCK_NAME_CAPACITY) {
        memset(state->name + name_length, 0, MOCK_NAME_CAPACITY - name_length);
    }
    return NOVA_EXT_OK;
}

int32_t nova_mock_extension_entry(const NovaExtensionInitInfo* init_info) {
    NovaGetProcAddressFn get_proc;
    NovaReportErrorFn report_fn;
    NovaLanguageRegisterFn register_fn;
    NovaValueCloneFn clone_fn;
    NovaValueReleaseFn release_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn debug_fn;
    void* token;
    uint32_t capabilities;
    if (init_info == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (init_info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (init_info->abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    /* Required minor is NOVA_EXT_ABI_MINOR (0), so any unsigned host minor is
     * at least as new; minor negotiation is exercised by the table check. */
    get_proc = init_info->get_proc_address;
    token = init_info->library_token;
    if (get_proc == NULL || token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    report_fn = (NovaReportErrorFn)get_proc("nova_report_error_v1");
    if (report_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    register_fn = (NovaLanguageRegisterFn)get_proc("nova_language_register_v1");
    if (register_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_language_register_v1");
    }
    clone_fn = (NovaValueCloneFn)get_proc("nova_value_clone_v1");
    if (clone_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_value_clone_v1");
    }
    release_fn = (NovaValueReleaseFn)get_proc("nova_value_release_v1");
    if (release_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_value_release_v1");
    }
    alloc_fn = (NovaAllocFn)get_proc("nova_alloc_v1");
    if (alloc_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_alloc_v1");
    }
    free_fn = (NovaFreeFn)get_proc("nova_free_v1");
    if (free_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_free_v1");
    }
    debug_fn = (NovaDebugTraceFn)get_proc("nova_debug_trace_v1");
    capabilities = NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_STATIC_TYPING | NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }
    {
        MockRuntime prev_runtime = g_mock_runtime;
        NovaLanguageTableV1 prev_table = g_mock_table;
        int32_t status;
        g_mock_runtime.library_token = token;
        g_mock_runtime.alloc_fn = alloc_fn;
        g_mock_runtime.free_fn = free_fn;
        g_mock_runtime.clone_fn = clone_fn;
        g_mock_runtime.release_fn = release_fn;
        g_mock_runtime.report_fn = report_fn;
        g_mock_runtime.debug_trace_fn = debug_fn;
        g_mock_runtime.capabilities = capabilities;
        memset(&g_mock_table, 0, sizeof(g_mock_table));
        g_mock_table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
        g_mock_table.abi_major = NOVA_EXT_ABI_MAJOR;
        g_mock_table.abi_minor = NOVA_EXT_ABI_MINOR;
        g_mock_table.capabilities = capabilities;
        g_mock_table.language_name = NOVA_MOCK_LANGUAGE_NAME;
        g_mock_table.language_name_len = (uint32_t)(sizeof(NOVA_MOCK_LANGUAGE_NAME) - 1u);
        g_mock_table.extension = NOVA_MOCK_EXTENSION_NAME;
        g_mock_table.extension_len = (uint32_t)(sizeof(NOVA_MOCK_EXTENSION_NAME) - 1u);
        g_mock_table.user_data = &g_mock_runtime;
        g_mock_table.create = mock_create;
        g_mock_table.destroy = mock_destroy;
        g_mock_table.call = mock_call;
        g_mock_table.get = mock_get;
        g_mock_table.set = mock_set;
        g_mock_table.snapshot = mock_snapshot;
        g_mock_table.restore = mock_restore;
        status = register_fn(token, &g_mock_table);
        if (status != NOVA_EXT_OK) {
            g_mock_runtime = prev_runtime;
            g_mock_table = prev_table;
            return status;
        }
        if (debug_fn != NULL) {
            debug_fn(token, "c99-mock init", 13u);
        }
        return NOVA_EXT_OK;
    }
}

/* ---- C99 Mock v2 plugin for live v1 -> v2 transactional upgrade & migration ---- */

#define MOCK_V2_STATE_MAGIC UINT64_C(0x4D4F434B39393032)
#define MOCK_SNAPSHOT_VERSION_V2 2u
#define MOCK_V2_SNAPSHOT_FIXED_SIZE 40u

typedef struct MockV2State {
    uint64_t magic;
    int64_t score;
    int64_t counter;
    int64_t bonus;
    uint32_t name_length;
    uint32_t migrated_from_v1;
    char name[MOCK_NAME_CAPACITY];
} MockV2State;

static MockRuntime g_mock_v2_runtime;
static NovaLanguageTableV1 g_mock_v2_table;

static void* mock_v2_create(void* user_data) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    void* memory = NULL;
    MockV2State* state;
    if (runtime == NULL || runtime->alloc_fn == NULL || runtime->library_token == NULL) {
        return NULL;
    }
    if (runtime->alloc_fn(runtime->library_token, NOVA_MOCK_V2_OWNER_DOMAIN, (uint32_t)sizeof(MockV2State), 8u,
                          &memory) != NOVA_EXT_OK) {
        return NULL;
    }
    if (memory == NULL) {
        return NULL;
    }
    state = (MockV2State*)memory;
    memset(state, 0, sizeof(*state));
    state->magic = MOCK_V2_STATE_MAGIC;
    state->score = 0;
    state->counter = 0;
    state->bonus = 0;
    state->migrated_from_v1 = 0u;
    state->name_length = 8u;
    memcpy(state->name, "c99-mock", 8u);
    return state;
}

static void mock_v2_destroy(void* instance, void* user_data) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockV2State* state = (MockV2State*)instance;
    if (runtime == NULL || runtime->free_fn == NULL || state == NULL) {
        return;
    }
    if (state->magic != MOCK_V2_STATE_MAGIC) {
        return;
    }
    state->magic = 0;
    (void)runtime->free_fn(runtime->library_token, NOVA_MOCK_V2_OWNER_DOMAIN, instance);
}

static int32_t mock_v2_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                            const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockV2State* state = (MockV2State*)instance;
    if (runtime == NULL || state == NULL || state->magic != MOCK_V2_STATE_MAGIC || method_name == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_equals(method_name, method_len, "add_score") != 0) {
        int64_t updated;
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64 || out_result == NULL) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (state->counter == INT64_MAX) {
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        updated = (int64_t)((uint64_t)state->score + (uint64_t)args[0].int_value);
        state->score = updated;
        state->counter += 1;
        write_int64(out_result, updated);
        return NOVA_EXT_OK;
    }
    if (name_equals(method_name, method_len, "get_score") != 0) {
        if (arg_count != 0u || out_result == NULL) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        write_int64(out_result, state->score);
        return NOVA_EXT_OK;
    }
    if (name_equals(method_name, method_len, "total_score") != 0) {
        int64_t total;
        if (arg_count != 0u || out_result == NULL) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        total = (int64_t)((uint64_t)state->score + (uint64_t)state->bonus);
        write_int64(out_result, total);
        return NOVA_EXT_OK;
    }
    if (name_equals(method_name, method_len, "reset") != 0) {
        if (arg_count != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->score = 0;
        state->counter = 0;
        state->bonus = 0;
        write_nil(out_result);
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t mock_v2_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                           NovaValue* out_value) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockV2State* state = (MockV2State*)instance;
    if (runtime == NULL || state == NULL || state->magic != MOCK_V2_STATE_MAGIC || property_name == NULL ||
        out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_equals(property_name, property_len, "score") != 0) {
        write_int64(out_value, state->score);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "counter") != 0) {
        write_int64(out_value, state->counter);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "bonus") != 0) {
        write_int64(out_value, state->bonus);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "version") != 0) {
        write_int64(out_value, 2);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "migrated") != 0) {
        write_int64(out_value, (int64_t)state->migrated_from_v1);
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "name") != 0) {
        memset(out_value, 0, sizeof(*out_value));
        out_value->kind = NOVA_VALUE_KIND_STRING;
        out_value->string_data = state->name;
        out_value->string_length = state->name_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t mock_v2_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                           const NovaValue* value) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockV2State* state = (MockV2State*)instance;
    if (runtime == NULL || state == NULL || state->magic != MOCK_V2_STATE_MAGIC || property_name == NULL ||
        value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_equals(property_name, property_len, "score") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->score = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "counter") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->counter = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "bonus") != 0) {
        if (value->kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->bonus = value->int_value;
        return NOVA_EXT_OK;
    }
    if (name_equals(property_name, property_len, "name") != 0) {
        if (value->kind != NOVA_VALUE_KIND_STRING || value->string_length > MOCK_NAME_CAPACITY ||
            (value->string_length > 0u && value->string_data == NULL)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (value->string_length > 0u) {
            memmove(state->name, value->string_data, value->string_length);
        }
        if (value->string_length < MOCK_NAME_CAPACITY) {
            memset(state->name + value->string_length, 0, MOCK_NAME_CAPACITY - value->string_length);
        }
        state->name_length = value->string_length;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t mock_v2_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                                uint32_t* out_written) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockV2State* state = (MockV2State*)instance;
    uint32_t needed;
    if (runtime == NULL || state == NULL || state->magic != MOCK_V2_STATE_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_bytes == NULL && out_written == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    needed = MOCK_V2_SNAPSHOT_FIXED_SIZE + state->name_length;
    if (out_written != NULL) {
        *out_written = needed;
    }
    if (out_bytes == NULL || out_capacity < needed) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    write_u32le(out_bytes, MOCK_SNAPSHOT_MAGIC);
    write_u32le(out_bytes + 4u, MOCK_SNAPSHOT_VERSION_V2);
    write_u64le(out_bytes + 8u, (uint64_t)state->score);
    write_u64le(out_bytes + 16u, (uint64_t)state->counter);
    write_u64le(out_bytes + 24u, (uint64_t)state->bonus);
    write_u32le(out_bytes + 32u, state->migrated_from_v1);
    write_u32le(out_bytes + 36u, state->name_length);
    if (state->name_length > 0u) {
        memcpy(out_bytes + MOCK_V2_SNAPSHOT_FIXED_SIZE, state->name, state->name_length);
    }
    return NOVA_EXT_OK;
}

static int32_t mock_v2_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    MockRuntime* runtime = (MockRuntime*)user_data;
    MockV2State* state = (MockV2State*)instance;
    uint32_t magic;
    uint32_t version;
    if (runtime == NULL || state == NULL || state->magic != MOCK_V2_STATE_MAGIC || bytes == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (byte_count < MOCK_SNAPSHOT_FIXED_SIZE) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    magic = read_u32le(bytes);
    version = read_u32le(bytes + 4u);
    if (magic != MOCK_SNAPSHOT_MAGIC) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (version == MOCK_SNAPSHOT_VERSION) {
        int64_t score = (int64_t)read_u64le(bytes + 8u);
        int64_t counter = (int64_t)read_u64le(bytes + 16u);
        uint32_t name_length = read_u32le(bytes + 24u);
        if (name_length > MOCK_NAME_CAPACITY || byte_count != MOCK_SNAPSHOT_FIXED_SIZE + name_length) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->score = score;
        state->counter = counter;
        state->bonus = 100;
        state->migrated_from_v1 = 1u;
        state->name_length = name_length;
        if (name_length > 0u) {
            memcpy(state->name, bytes + MOCK_SNAPSHOT_FIXED_SIZE, name_length);
        }
        if (name_length < MOCK_NAME_CAPACITY) {
            memset(state->name + name_length, 0, MOCK_NAME_CAPACITY - name_length);
        }
        return NOVA_EXT_OK;
    }
    if (version == MOCK_SNAPSHOT_VERSION_V2) {
        int64_t score;
        int64_t counter;
        int64_t bonus;
        uint32_t migrated;
        uint32_t name_length;
        if (byte_count < MOCK_V2_SNAPSHOT_FIXED_SIZE) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        score = (int64_t)read_u64le(bytes + 8u);
        counter = (int64_t)read_u64le(bytes + 16u);
        bonus = (int64_t)read_u64le(bytes + 24u);
        migrated = read_u32le(bytes + 32u);
        name_length = read_u32le(bytes + 36u);
        if (name_length > MOCK_NAME_CAPACITY || byte_count != MOCK_V2_SNAPSHOT_FIXED_SIZE + name_length) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        state->score = score;
        state->counter = counter;
        state->bonus = bonus;
        state->migrated_from_v1 = migrated;
        state->name_length = name_length;
        if (name_length > 0u) {
            memcpy(state->name, bytes + MOCK_V2_SNAPSHOT_FIXED_SIZE, name_length);
        }
        if (name_length < MOCK_NAME_CAPACITY) {
            memset(state->name + name_length, 0, MOCK_NAME_CAPACITY - name_length);
        }
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_STATE;
}

int32_t nova_mock_v2_extension_entry(const NovaExtensionInitInfo* init_info) {
    NovaGetProcAddressFn get_proc;
    NovaReportErrorFn report_fn;
    NovaLanguageRegisterFn register_fn;
    NovaValueCloneFn clone_fn;
    NovaValueReleaseFn release_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaDebugTraceFn debug_fn;
    void* token;
    uint32_t capabilities;
    if (init_info == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (init_info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (init_info->abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    get_proc = init_info->get_proc_address;
    token = init_info->library_token;
    if (get_proc == NULL || token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    report_fn = (NovaReportErrorFn)get_proc("nova_report_error_v1");
    if (report_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    register_fn = (NovaLanguageRegisterFn)get_proc("nova_language_register_v1");
    if (register_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_language_register_v1");
    }
    clone_fn = (NovaValueCloneFn)get_proc("nova_value_clone_v1");
    if (clone_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_value_clone_v1");
    }
    release_fn = (NovaValueReleaseFn)get_proc("nova_value_release_v1");
    if (release_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_value_release_v1");
    }
    alloc_fn = (NovaAllocFn)get_proc("nova_alloc_v1");
    if (alloc_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_alloc_v1");
    }
    free_fn = (NovaFreeFn)get_proc("nova_free_v1");
    if (free_fn == NULL) {
        return report_missing_proc(report_fn, token, "nova_free_v1");
    }
    debug_fn = (NovaDebugTraceFn)get_proc("nova_debug_trace_v1");
    capabilities = NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_STATIC_TYPING | NOVA_LANG_CAP_HOT_RELOAD |
                   NOVA_LANG_CAP_STATE_MIGRATION;
    if (debug_fn != NULL) {
        capabilities |= NOVA_LANG_CAP_DEBUG_TRACE;
    }
    {
        MockRuntime prev_runtime = g_mock_v2_runtime;
        NovaLanguageTableV1 prev_table = g_mock_v2_table;
        int32_t status;
        g_mock_v2_runtime.library_token = token;
        g_mock_v2_runtime.alloc_fn = alloc_fn;
        g_mock_v2_runtime.free_fn = free_fn;
        g_mock_v2_runtime.clone_fn = clone_fn;
        g_mock_v2_runtime.release_fn = release_fn;
        g_mock_v2_runtime.report_fn = report_fn;
        g_mock_v2_runtime.debug_trace_fn = debug_fn;
        g_mock_v2_runtime.capabilities = capabilities;
        memset(&g_mock_v2_table, 0, sizeof(g_mock_v2_table));
        g_mock_v2_table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
        g_mock_v2_table.abi_major = NOVA_EXT_ABI_MAJOR;
        g_mock_v2_table.abi_minor = init_info->abi_minor;
        g_mock_v2_table.capabilities = capabilities;
        g_mock_v2_table.language_name = NOVA_MOCK_LANGUAGE_NAME;
        g_mock_v2_table.language_name_len = (uint32_t)(sizeof(NOVA_MOCK_LANGUAGE_NAME) - 1u);
        g_mock_v2_table.extension = NOVA_MOCK_EXTENSION_NAME;
        g_mock_v2_table.extension_len = (uint32_t)(sizeof(NOVA_MOCK_EXTENSION_NAME) - 1u);
        g_mock_v2_table.user_data = &g_mock_v2_runtime;
        g_mock_v2_table.create = mock_v2_create;
        g_mock_v2_table.destroy = mock_v2_destroy;
        g_mock_v2_table.call = mock_v2_call;
        g_mock_v2_table.get = mock_v2_get;
        g_mock_v2_table.set = mock_v2_set;
        g_mock_v2_table.snapshot = mock_v2_snapshot;
        g_mock_v2_table.restore = mock_v2_restore;
        status = register_fn(token, &g_mock_v2_table);
        if (status != NOVA_EXT_OK) {
            g_mock_v2_runtime = prev_runtime;
            g_mock_v2_table = prev_table;
            return status;
        }
        if (debug_fn != NULL) {
            debug_fn(token, "c99-mock v2 init", 16u);
        }
        return NOVA_EXT_OK;
    }
}
