#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct ShortInitInfoAlign {
    char pad;
    NovaExtensionInitInfo value;
} ShortInitInfoAlign;

typedef struct ShortTableAlign {
    char pad;
    NovaLanguageTableV1 value;
} ShortTableAlign;

typedef char nova_short_init_req_check[(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                                        NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo))
                                           ? 1
                                           : -1];
typedef char nova_short_table_req_check[(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE > sizeof(uint32_t) &&
                                         NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE - sizeof(uint32_t) <= UINT32_MAX)
                                            ? 1
                                            : -1];

#define SHORT_INIT_INFO_ALIGN (offsetof(ShortInitInfoAlign, value))
#define SHORT_TABLE_ALIGN (offsetof(ShortTableAlign, value))

static int is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && align != 0u && (((uintptr_t)ptr) & (align - 1u)) == 0u) ? 1 : 0;
}

int32_t nova_sust03_short_struct_entry(const NovaExtensionInitInfo* init_info) {
    NovaExtensionInitInfo local_info;
    uint32_t init_size = 0u;
    NovaLanguageRegisterFn reg_fn;
    size_t short_size;
    uint32_t short_u32;
    void* buf;
    int32_t status;

    if (!is_aligned(init_info, SHORT_INIT_INFO_ALIGN)) {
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
    /* Allocate exact truncated size on heap so ASan detects any OOB read past struct_size. */
    short_size = NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE - sizeof(uint32_t);
    buf = malloc(short_size);
    if (buf == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (!is_aligned(buf, SHORT_TABLE_ALIGN)) {
        free(buf);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    memset(buf, 0, short_size);
    short_u32 = (uint32_t)short_size;
    memcpy(buf, &short_u32, sizeof(short_u32));
    status = reg_fn(local_info.library_token, (const NovaLanguageTableV1*)buf);
    free(buf);
    return status;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_short_struct_entry(init_info);
}
#endif
