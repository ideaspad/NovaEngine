/* Minimal ISO C99 native Windows test plugin DLL for Wave 4 manifest wiring tests (zero STL). */
#include "nova_extension_api.h"
#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct Win32TestPluginState {
    int64_t value;
} Win32TestPluginState;

static NovaLanguageTableV1 g_default_table;
static NovaLanguageTableV1 g_custom_table;
static NovaLanguageTableV1 g_secondary_table;
static NovaLanguageTableV1 g_partial_table;
static NovaLanguageTableV1 g_stateful_table;
static Win32TestPluginState g_stateful_instance;

static void* test_create(void* user_data) {
    (void)user_data;
    return NULL;
}

static void test_destroy(void* instance, void* user_data) {
    (void)instance;
    (void)user_data;
}

static int32_t test_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                         const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    (void)instance;
    (void)user_data;
    (void)method_name;
    (void)method_len;
    (void)args;
    (void)arg_count;
    if (out_result != NULL) {
        memset(out_result, 0, sizeof(*out_result));
    }
    return NOVA_EXT_OK;
}

static int32_t test_get(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                        NovaValue* out_value) {
    (void)instance;
    (void)user_data;
    (void)prop_name;
    (void)prop_len;
    if (out_value != NULL) {
        memset(out_value, 0, sizeof(*out_value));
    }
    return NOVA_EXT_OK;
}

static int32_t test_set(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                        const NovaValue* value) {
    (void)instance;
    (void)user_data;
    (void)prop_name;
    (void)prop_len;
    (void)value;
    return NOVA_EXT_OK;
}

static int32_t test_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                             uint32_t* out_written) {
    (void)instance;
    (void)user_data;
    (void)out_bytes;
    (void)out_capacity;
    if (out_written != NULL) {
        *out_written = 0u;
    }
    return NOVA_EXT_OK;
}

static int32_t test_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    (void)instance;
    (void)user_data;
    (void)bytes;
    (void)byte_count;
    return NOVA_EXT_OK;
}

static void* stateful_create(void* user_data) {
    (void)user_data;
    g_stateful_instance.value = 42;
    return &g_stateful_instance;
}

static void stateful_destroy(void* instance, void* user_data) {
    (void)user_data;
    if (instance != NULL) {
        ((Win32TestPluginState*)instance)->value = 0;
    }
}

static int32_t stateful_get(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                            NovaValue* out_value) {
    const Win32TestPluginState* st = (const Win32TestPluginState*)instance;
    (void)user_data;
    if (st == NULL || prop_name == NULL || out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (prop_len != 5u || memcmp(prop_name, "value", 5u) != 0) {
        return NOVA_EXT_ERR_NOT_FOUND;
    }
    memset(out_value, 0, sizeof(*out_value));
    out_value->kind = NOVA_VALUE_KIND_INT64;
    out_value->int_value = st->value;
    return NOVA_EXT_OK;
}

static int32_t stateful_set(void* instance, void* user_data, const char* prop_name, uint32_t prop_len,
                            const NovaValue* value) {
    Win32TestPluginState* st = (Win32TestPluginState*)instance;
    (void)user_data;
    if (st == NULL || prop_name == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (prop_len != 5u || memcmp(prop_name, "value", 5u) != 0) {
        return NOVA_EXT_ERR_NOT_FOUND;
    }
    if (value->kind != NOVA_VALUE_KIND_INT64) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    st->value = value->int_value;
    return NOVA_EXT_OK;
}

static int32_t stateful_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                                 uint32_t* out_written) {
    const Win32TestPluginState* st = (const Win32TestPluginState*)instance;
    (void)user_data;
    if (st == NULL || out_written == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *out_written = (uint32_t)sizeof(int64_t);
    if (out_bytes == NULL || out_capacity < (uint32_t)sizeof(int64_t)) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(out_bytes, &st->value, sizeof(int64_t));
    return NOVA_EXT_OK;
}

static int32_t stateful_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    Win32TestPluginState* st = (Win32TestPluginState*)instance;
    (void)user_data;
    if (st == NULL || bytes == NULL || byte_count != (uint32_t)sizeof(int64_t)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memcpy(&st->value, bytes, sizeof(int64_t));
    return NOVA_EXT_OK;
}

static int32_t register_language(const NovaExtensionInitInfo* init_info, NovaLanguageTableV1* table,
                                 const char* lang_name, const char* ext_name, int use_stateful) {
    NovaLanguageRegisterFn register_fn = NULL;
    NovaProcFn raw_proc = NULL;
    if (init_info == NULL || init_info->get_proc_address == NULL || table == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (init_info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (init_info->abi_major != NOVA_EXT_ABI_MAJOR) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    raw_proc = init_info->get_proc_address("nova_language_register_v1");
    if (raw_proc == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memcpy(&register_fn, &raw_proc, sizeof(register_fn));

    memset(table, 0, sizeof(*table));
    table->struct_size = (uint32_t)sizeof(*table);
    table->abi_major = NOVA_EXT_ABI_MAJOR;
    table->abi_minor = init_info->abi_minor;
    table->capabilities = NOVA_LANG_CAP_HOT_RELOAD | (use_stateful ? NOVA_LANG_CAP_STATE_MIGRATION : 0u);
    table->language_name = lang_name;
    table->language_name_len = (uint32_t)strlen(lang_name);
    table->extension = ext_name;
    table->extension_len = (uint32_t)strlen(ext_name);
    if (use_stateful) {
        table->create = stateful_create;
        table->destroy = stateful_destroy;
        table->call = test_call;
        table->get = stateful_get;
        table->set = stateful_set;
        table->snapshot = stateful_snapshot;
        table->restore = stateful_restore;
    } else {
        table->create = test_create;
        table->destroy = test_destroy;
        table->call = test_call;
        table->get = test_get;
        table->set = test_set;
        table->snapshot = test_snapshot;
        table->restore = test_restore;
    }
    return register_fn(init_info->library_token, table);
}

NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info) {
    return register_language(init_info, &g_default_table, "win32-default-plugin", "w32a", 0);
}

NOVA_EXTENSION_EXPORT int32_t nova_win32_custom_entry(const NovaExtensionInitInfo* init_info) {
    return register_language(init_info, &g_custom_table, "win32-custom-plugin", "w32b", 0);
}

NOVA_EXTENSION_EXPORT int32_t nova_win32_secondary_entry(const NovaExtensionInitInfo* init_info) {
    return register_language(init_info, &g_secondary_table, "win32-secondary-plugin", "w32c", 0);
}

NOVA_EXTENSION_EXPORT int32_t nova_win32_stateful_entry(const NovaExtensionInitInfo* init_info) {
    return register_language(init_info, &g_stateful_table, "win32-stateful-plugin", "w32s", 1);
}

NOVA_EXTENSION_EXPORT int32_t nova_win32_failing_entry(const NovaExtensionInitInfo* init_info) {
    (void)init_info;
    return NOVA_EXT_ERR_INVALID_STATE;
}

/* Exercises partial-init failure recovery: allocates via host domain allocator, registers a
 * language, frees its temporary allocation cleanly, and returns an error so the loader must
 * close the DLL and roll back any previously loaded plugins in the session. */
NOVA_EXTENSION_EXPORT int32_t nova_win32_partial_alloc_fail_entry(const NovaExtensionInitInfo* init_info) {
    NovaProcFn alloc_raw = NULL;
    NovaProcFn free_raw = NULL;
    NovaAllocFn alloc_fn = NULL;
    NovaFreeFn free_fn = NULL;
    void* block = NULL;
    int32_t st;
    if (init_info == NULL || init_info->get_proc_address == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    alloc_raw = init_info->get_proc_address("nova_alloc_v1");
    free_raw = init_info->get_proc_address("nova_free_v1");
    if (alloc_raw == NULL || free_raw == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memcpy(&alloc_fn, &alloc_raw, sizeof(alloc_fn));
    memcpy(&free_fn, &free_raw, sizeof(free_fn));
    st = alloc_fn(init_info->library_token, 1u, 128u, 16u, &block);
    if (st != NOVA_EXT_OK || block == NULL) {
        return st != NOVA_EXT_OK ? st : NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    memset(block, 0x5A, 128u);
    (void)register_language(init_info, &g_partial_table, "win32-partial-plugin", "w32p", 0);
    (void)free_fn(init_info->library_token, 1u, block);
    return NOVA_EXT_ERR_INVALID_STATE;
}
