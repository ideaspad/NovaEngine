#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct BadMajorInitInfoAlign {
    char pad;
    NovaExtensionInitInfo value;
} BadMajorInitInfoAlign;

typedef char nova_bad_major_init_req_check[(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                                            NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo))
                                               ? 1
                                               : -1];
typedef char nova_bad_major_overflow_check[(NOVA_EXT_ABI_MAJOR < UINT32_MAX) ? 1 : -1];

#define BAD_MAJOR_INIT_INFO_ALIGN (offsetof(BadMajorInitInfoAlign, value))

static int is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && align != 0u && (((uintptr_t)ptr) & (align - 1u)) == 0u) ? 1 : 0;
}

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
    NovaExtensionInitInfo local_info;
    uint32_t init_size = 0u;
    NovaLanguageRegisterFn reg_fn;
    NovaLanguageTableV1 table;
    static const char kLangName[] = "sust03-bad-major";
    static const char kExt[] = "bm";

    if (!is_aligned(init_info, BAD_MAJOR_INIT_INFO_ALIGN)) {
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
    if (reg_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    memset(&table, 0, sizeof(table));
    table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    table.abi_major = NOVA_EXT_ABI_MAJOR + 1u; /* Incompatible major ABI version */
    table.abi_minor = 0u;
    table.language_name = kLangName;
    table.language_name_len = (uint32_t)(sizeof(kLangName) - 1u);
    table.extension = kExt;
    table.extension_len = (uint32_t)(sizeof(kExt) - 1u);
    table.create = bad_create;
    table.destroy = bad_destroy;
    table.call = bad_call;
    table.get = bad_get;
    table.set = bad_set;
    table.snapshot = bad_snapshot;
    table.restore = bad_restore;
    return reg_fn(local_info.library_token, &table);
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_bad_major_entry(init_info);
}
#endif
