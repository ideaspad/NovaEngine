#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static void* bad_create(void* user_data) {
    (void)user_data;
    return NULL;
}
static void bad_destroy(void* instance, void* user_data) {
    (void)instance;
    (void)user_data;
}
static int32_t bad_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                        const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    (void)instance;
    (void)user_data;
    (void)method_name;
    (void)method_len;
    (void)args;
    (void)arg_count;
    (void)out_result;
    return NOVA_EXT_ERR_ABI_MISMATCH;
}
static int32_t bad_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                       NovaValue* out_value) {
    (void)instance;
    (void)user_data;
    (void)property_name;
    (void)property_len;
    (void)out_value;
    return NOVA_EXT_ERR_ABI_MISMATCH;
}
static int32_t bad_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                       const NovaValue* value) {
    (void)instance;
    (void)user_data;
    (void)property_name;
    (void)property_len;
    (void)value;
    return NOVA_EXT_ERR_ABI_MISMATCH;
}
static int32_t bad_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                            uint32_t* out_written) {
    (void)instance;
    (void)user_data;
    (void)out_bytes;
    (void)out_capacity;
    (void)out_written;
    return NOVA_EXT_ERR_ABI_MISMATCH;
}
static int32_t bad_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    (void)instance;
    (void)user_data;
    (void)bytes;
    (void)byte_count;
    return NOVA_EXT_ERR_ABI_MISMATCH;
}

int32_t nova_sust03_bad_major_entry(const NovaExtensionInitInfo* init_info) {
    NovaLanguageRegisterFn reg_fn;
    NovaLanguageTableV1 table;
    if (init_info == NULL || init_info->get_proc_address == NULL || init_info->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    reg_fn = (NovaLanguageRegisterFn)init_info->get_proc_address("nova_language_register_v1");
    if (reg_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memset(&table, 0, sizeof(table));
    table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table.abi_major = 2u; /* Incompatible major ABI version */
    table.abi_minor = 0u;
    table.language_name = "sust03-bad-major";
    table.language_name_len = 16u;
    table.extension = "bm";
    table.extension_len = 2u;
    table.create = bad_create;
    table.destroy = bad_destroy;
    table.call = bad_call;
    table.get = bad_get;
    table.set = bad_set;
    table.snapshot = bad_snapshot;
    table.restore = bad_restore;
    return reg_fn(init_info->library_token, &table);
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_bad_major_entry(init_info);
}
#endif
