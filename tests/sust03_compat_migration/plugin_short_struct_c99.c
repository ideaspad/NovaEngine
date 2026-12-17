#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int32_t nova_sust03_short_struct_entry(const NovaExtensionInitInfo* init_info) {
    NovaLanguageRegisterFn reg_fn;
    size_t short_size;
    uint32_t short_u32;
    void* buf;
    int32_t status;
    if (init_info == NULL || init_info->get_proc_address == NULL || init_info->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    reg_fn = (NovaLanguageRegisterFn)init_info->get_proc_address("nova_language_register_v1");
    if (reg_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    /* Allocate exact truncated size on heap so ASan detects any OOB read past struct_size. */
    short_size = NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE - 4u;
    buf = malloc(short_size);
    if (buf == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    memset(buf, 0, short_size);
    short_u32 = (uint32_t)short_size;
    memcpy(buf, &short_u32, sizeof(short_u32));
    status = reg_fn(init_info->library_token, (const NovaLanguageTableV1*)buf);
    free(buf);
    return status;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_short_struct_entry(init_info);
}
#endif
