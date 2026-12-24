#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define REC06_FAIL_DOMAIN 105u
#define REC06_TEMP_BYTES 64u
#define REC06_TEMP_ALIGN 16u
#define REC06_ORPHAN_BYTES 192u
#define REC06_ORPHAN_ALIGN 32u

typedef struct PfInitInfoAlign {
    char pad;
    NovaExtensionInitInfo value;
} PfInitInfoAlign;

typedef char nova_pf_init_req_check[(NOVA_EXT_INIT_INFO_REQUIRED_SIZE >= sizeof(uint32_t) &&
                                     NOVA_EXT_INIT_INFO_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfo))
                                        ? 1
                                        : -1];

#define PF_INIT_INFO_ALIGN (offsetof(PfInitInfoAlign, value))

static int is_aligned(const void* ptr, size_t align) {
    return (ptr != NULL && align != 0u && (((uintptr_t)ptr) & (align - 1u)) == 0u) ? 1 : 0;
}

static void* pf_create(void* user_data) {
    (void)user_data;
    return NULL;
}
static void pf_destroy(void* instance, void* user_data) {
    (void)instance;
    (void)user_data;
}
static int32_t pf_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                       const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    (void)instance;
    (void)user_data;
    (void)method_name;
    (void)method_len;
    (void)args;
    (void)arg_count;
    (void)out_result;
    return NOVA_EXT_ERR_INVALID_STATE;
}
static int32_t pf_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      NovaValue* out_value) {
    (void)instance;
    (void)user_data;
    (void)property_name;
    (void)property_len;
    (void)out_value;
    return NOVA_EXT_ERR_INVALID_STATE;
}
static int32_t pf_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                      const NovaValue* value) {
    (void)instance;
    (void)user_data;
    (void)property_name;
    (void)property_len;
    (void)value;
    return NOVA_EXT_ERR_INVALID_STATE;
}
static int32_t pf_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                           uint32_t* out_written) {
    (void)instance;
    (void)user_data;
    (void)out_bytes;
    (void)out_capacity;
    (void)out_written;
    return NOVA_EXT_ERR_INVALID_STATE;
}
static int32_t pf_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    (void)instance;
    (void)user_data;
    (void)bytes;
    (void)byte_count;
    return NOVA_EXT_ERR_INVALID_STATE;
}

int32_t nova_sust03_partial_fail_entry(const NovaExtensionInitInfo* init_info) {
    NovaExtensionInitInfo local_info;
    uint32_t init_size = 0u;
    NovaLanguageRegisterFn reg_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    NovaReportErrorFn report_fn;
    NovaLanguageTableV1 first_lang;
    NovaLanguageTableV1 second_lang;
    void* temp_alloc = NULL;
    void* orphan_alloc = NULL;
    int32_t status;
    static const char kFirstExt[] = "r6";
    static const char kSecondLangName[] = "sust03-rec06-b";
    static const char kSecondExt[] = "rb";
    static const char kDiagMsg[] = "REC-06 injected partial init failure on second language";
    static const char kUnexpectedOkMsg[] = "REC-06 host unexpectedly accepted invalid second language";

    if (!is_aligned(init_info, PF_INIT_INFO_ALIGN)) {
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
    alloc_fn = (NovaAllocFn)local_info.get_proc_address("nova_alloc_v1");
    free_fn = (NovaFreeFn)local_info.get_proc_address("nova_free_v1");
    report_fn = (NovaReportErrorFn)local_info.get_proc_address("nova_report_error_v1");
    if (reg_fn == NULL || alloc_fn == NULL || free_fn == NULL || report_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }

    /* Step 1: Register first language cleanly (must be rolled back by host when step 3 fails). */
    memset(&first_lang, 0, sizeof(first_lang));
    first_lang.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    first_lang.abi_major = NOVA_EXT_ABI_MAJOR;
    first_lang.abi_minor = NOVA_EXT_ABI_MINOR;
    first_lang.language_name = NOVA_SUST03_REC06_LANG_NAME;
    first_lang.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_REC06_LANG_NAME) - 1u);
    first_lang.extension = kFirstExt;
    first_lang.extension_len = (uint32_t)(sizeof(kFirstExt) - 1u);
    first_lang.create = pf_create;
    first_lang.destroy = pf_destroy;
    first_lang.call = pf_call;
    first_lang.get = pf_get;
    first_lang.set = pf_set;
    first_lang.snapshot = pf_snapshot;
    first_lang.restore = pf_restore;
    status = reg_fn(local_info.library_token, &first_lang);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    /* Step 2: Allocate two host blocks, free one early (no double-free), leave one orphaned (rollback must free). */
    status = alloc_fn(local_info.library_token, REC06_FAIL_DOMAIN, REC06_TEMP_BYTES, REC06_TEMP_ALIGN, &temp_alloc);
    if (status != NOVA_EXT_OK || temp_alloc == NULL) {
        return status != NOVA_EXT_OK ? status : NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (!is_aligned(temp_alloc, REC06_TEMP_ALIGN)) {
        (void)free_fn(local_info.library_token, REC06_FAIL_DOMAIN, temp_alloc);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    status =
        alloc_fn(local_info.library_token, REC06_FAIL_DOMAIN, REC06_ORPHAN_BYTES, REC06_ORPHAN_ALIGN, &orphan_alloc);
    if (status != NOVA_EXT_OK || orphan_alloc == NULL) {
        (void)free_fn(local_info.library_token, REC06_FAIL_DOMAIN, temp_alloc);
        return status != NOVA_EXT_OK ? status : NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (!is_aligned(orphan_alloc, REC06_ORPHAN_ALIGN)) {
        (void)free_fn(local_info.library_token, REC06_FAIL_DOMAIN, orphan_alloc);
        (void)free_fn(local_info.library_token, REC06_FAIL_DOMAIN, temp_alloc);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    memset(orphan_alloc, 0x5A, REC06_ORPHAN_BYTES);
    status = free_fn(local_info.library_token, REC06_FAIL_DOMAIN, temp_alloc);
    temp_alloc = NULL;
    if (status != NOVA_EXT_OK) {
        (void)free_fn(local_info.library_token, REC06_FAIL_DOMAIN, orphan_alloc);
        return NOVA_EXT_ERR_INVALID_STATE;
    }

    /* Step 3: Second registration fails mid-init (missing restore callback). */
    second_lang = first_lang;
    second_lang.language_name = kSecondLangName;
    second_lang.language_name_len = (uint32_t)(sizeof(kSecondLangName) - 1u);
    second_lang.extension = kSecondExt;
    second_lang.extension_len = (uint32_t)(sizeof(kSecondExt) - 1u);
    second_lang.restore = NULL;
    status = reg_fn(local_info.library_token, &second_lang);
    if (status != NOVA_EXT_OK) {
        (void)report_fn(local_info.library_token, kDiagMsg, (uint32_t)(sizeof(kDiagMsg) - 1u), status);
        return status;
    }

    /* Defensive guard: if a buggy host accepted NULL restore, clean up orphan_alloc and fail. */
    (void)free_fn(local_info.library_token, REC06_FAIL_DOMAIN, orphan_alloc);
    (void)report_fn(local_info.library_token, kUnexpectedOkMsg, (uint32_t)(sizeof(kUnexpectedOkMsg) - 1u),
                    NOVA_EXT_ERR_INVALID_STATE);
    return NOVA_EXT_ERR_INVALID_STATE;
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_partial_fail_entry(init_info);
}
#endif
