/* Minimal ISO C99 native Windows test plugin DLL for Wave 4 manifest wiring tests (zero STL). */
#include "nova_extension_api.h"
#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct Win32TestPluginState {
    int64_t value;
} Win32TestPluginState;

static NovaLanguageTableV1 g_table;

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

static int32_t register_language(const NovaExtensionInitInfo* init_info, const char* lang_name,
                                 const char* ext_name) {
    NovaLanguageRegisterFn register_fn = NULL;
    NovaProcFn raw_proc = NULL;
    if (init_info == NULL || init_info->get_proc_address == NULL) {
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

    memset(&g_table, 0, sizeof(g_table));
    g_table.struct_size = (uint32_t)sizeof(g_table);
    g_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_table.abi_minor = init_info->abi_minor;
    g_table.capabilities = NOVA_LANG_CAP_HOT_RELOAD;
    g_table.language_name = lang_name;
    g_table.language_name_len = (uint32_t)strlen(lang_name);
    g_table.extension = ext_name;
    g_table.extension_len = (uint32_t)strlen(ext_name);
    g_table.create = test_create;
    g_table.destroy = test_destroy;
    g_table.call = test_call;
    g_table.get = test_get;
    g_table.set = test_set;
    g_table.snapshot = test_snapshot;
    g_table.restore = test_restore;
    return register_fn(init_info->library_token, &g_table);
}

NOVA_EXTENSION_EXPORT int32_t nova_extension_get_entry(const NovaExtensionInitInfo* init_info) {
    return register_language(init_info, "win32-default-plugin", "w32a");
}

NOVA_EXTENSION_EXPORT int32_t nova_win32_custom_entry(const NovaExtensionInitInfo* init_info) {
    return register_language(init_info, "win32-custom-plugin", "w32b");
}

NOVA_EXTENSION_EXPORT int32_t nova_win32_failing_entry(const NovaExtensionInitInfo* init_info) {
    (void)init_info;
    return NOVA_EXT_ERR_INVALID_STATE;
}
