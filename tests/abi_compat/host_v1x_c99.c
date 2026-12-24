#include "host_v1x_c99.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int32_t validate_token(void* library_token, NovaCompatHostV1X** out_host) {
    NovaCompatTokenV1X* token;
    NovaCompatHostV1X* host;
    if (library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    token = (NovaCompatTokenV1X*)library_token;
    if (token->magic != NOVA_COMPAT_TOKEN_MAGIC || token->host == NULL) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    host = token->host;
    if (host->magic != NOVA_COMPAT_HOST_MAGIC || host->active_token != token ||
        token->generation != host->token_generation) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    if (out_host != NULL) {
        *out_host = host;
    }
    return NOVA_EXT_OK;
}

static void set_diag(NovaCompatHostV1X* host, const char* message, uint32_t length, int32_t status) {
    uint32_t copy_len = length;
    if (host == NULL) {
        return;
    }
    if (copy_len > NOVA_EXT_DIAGNOSTIC_CAPACITY - 1u) {
        copy_len = NOVA_EXT_DIAGNOSTIC_CAPACITY - 1u;
    }
    if (copy_len > 0u && message != NULL) {
        memcpy(host->diagnostic, message, copy_len);
    }
    host->diagnostic[copy_len] = '\0';
    host->last_status = status;
}

static void set_diag_text(NovaCompatHostV1X* host, const char* message, int32_t status) {
    if (message == NULL) {
        message = "";
    }
    set_diag(host, message, (uint32_t)strlen(message), status);
}

static int32_t v1x_value_clone(void* library_token, NovaValue* dst, const NovaValue* src) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (dst == NULL || NovaValue_IsWellFormed(src) == 0u) {
        set_diag_text(host, "invalid value clone args", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *dst = *src;
    return NOVA_EXT_OK;
}

static int32_t v1x_value_release(void* library_token, NovaValue* value) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(value, 0, sizeof(*value));
    return NOVA_EXT_OK;
}

static int32_t v1x_report_error(void* library_token, const char* utf8, uint32_t len, int32_t status_code) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (len > 0u && utf8 == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    set_diag(host, utf8, len, status_code);
    return NOVA_EXT_OK;
}

static int32_t v1x_alloc(void* library_token, uint32_t owner_domain, uint32_t size_bytes, uint32_t alignment,
                         void** out_ptr) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    uint32_t i;
    uint32_t slot = NOVA_EXT_MAX_ALLOCATIONS;
    uint64_t total;
    void* base;
    uintptr_t aligned;
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (out_ptr == NULL || owner_domain == 0u || size_bytes == 0u || alignment == 0u ||
        (alignment & (alignment - 1u)) != 0u || alignment > 65536u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
        if (host->allocations[i].in_use == 0u) {
            slot = i;
            break;
        }
    }
    if (slot == NOVA_EXT_MAX_ALLOCATIONS) {
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    total = (uint64_t)size_bytes + (uint64_t)alignment - 1u;
    if (total > (uint64_t)SIZE_MAX || size_bytes > UINT32_MAX - host->active_alloc_bytes) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    base = malloc((size_t)total);
    if (base == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    aligned = ((uintptr_t)base + (uintptr_t)alignment - 1u) & ~((uintptr_t)alignment - 1u);
    host->allocations[slot].in_use = 1u;
    host->allocations[slot].owner_domain = owner_domain;
    host->allocations[slot].size_bytes = size_bytes;
    host->allocations[slot].alignment = alignment;
    host->allocations[slot].user_ptr = (void*)aligned;
    host->allocations[slot].base_ptr = base;
    host->active_alloc_count += 1u;
    host->active_alloc_bytes += size_bytes;
    *out_ptr = (void*)aligned;
    return NOVA_EXT_OK;
}

static int32_t v1x_free(void* library_token, uint32_t caller_domain, void* ptr) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    uint32_t i;
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (ptr == NULL || caller_domain == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < NOVA_EXT_MAX_ALLOCATIONS; ++i) {
        NovaLanguageAllocation* a = &host->allocations[i];
        if (a->in_use != 0u && a->user_ptr == ptr) {
            if (a->owner_domain != caller_domain) {
                set_diag_text(host, "cross-domain free rejected", NOVA_EXT_ERR_CROSS_DOMAIN);
                return NOVA_EXT_ERR_CROSS_DOMAIN;
            }
            host->active_alloc_count -= 1u;
            host->active_alloc_bytes -= a->size_bytes;
            free(a->base_ptr);
            memset(a, 0, sizeof(*a));
            return NOVA_EXT_OK;
        }
    }
    return NOVA_EXT_ERR_INVALID_ARGUMENT;
}

static void v1x_debug_trace(void* library_token, const char* utf8, uint32_t len) {
    NovaCompatHostV1X* host = NULL;
    (void)utf8;
    (void)len;
    if (validate_token(library_token, &host) == NOVA_EXT_OK) {
        host->trace_count += 1u;
    }
}

int32_t nova_v1x_telemetry_mark_v1_1(void* library_token, uint32_t tag, int64_t value) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (host->abi_minor < NOVA_EXT_ABI_MINOR_V1_1) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    (void)tag;
    host->telemetry_count += 1u;
    host->telemetry_sum += value;
    return NOVA_EXT_OK;
}

int32_t nova_v1x_async_fence_v1_2(void* library_token, uint64_t fence_id, uint32_t* out_epoch) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (host->abi_minor < NOVA_EXT_ABI_MINOR_V1_2) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (out_epoch == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    host->fence_count += 1u;
    host->last_fence_id = fence_id;
    host->session_epoch += 1u;
    *out_epoch = host->session_epoch;
    return NOVA_EXT_OK;
}

int32_t nova_v1x_language_register_v1(void* library_token, const NovaLanguageTableV1* table) {
    NovaCompatHostV1X* host = NULL;
    int32_t status = validate_token(library_token, &host);
    uint32_t i;
    uint32_t free_index = NOVA_EXT_MAX_LANGUAGES;
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (table == NULL) {
        set_diag_text(host, "language table is null", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NovaExt_IsStructSizeValid(NovaExt_ReadStructSize(table), NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE) == 0u) {
        set_diag_text(host, "language table struct_size shorter than required prefix", NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (table->abi_major != NOVA_EXT_ABI_MAJOR) {
        set_diag_text(host, "language table ABI major mismatch", NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (table->abi_minor > host->abi_minor) {
        set_diag_text(host, "host ABI minor is lower than language table requires", NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if ((table->abi_minor >= NOVA_EXT_ABI_MINOR_V1_2 &&
         table->struct_size < (uint32_t)sizeof(NovaLanguageTableV1_2)) ||
        (table->abi_minor >= NOVA_EXT_ABI_MINOR_V1_1 &&
         table->struct_size < (uint32_t)sizeof(NovaLanguageTableV1_1))) {
        set_diag_text(host, "language table struct_size shorter than declared minor version",
                      NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(table->struct_size, NovaLanguageTableV1_1, reserved_v11)) {
        uint32_t reserved_v11 = 0u;
        memcpy(&reserved_v11, ((const unsigned char*)table) + offsetof(NovaLanguageTableV1_1, reserved_v11),
               sizeof(reserved_v11));
        if (reserved_v11 != 0u) {
            set_diag_text(host, "language table reserved_v11 must be zero", NOVA_EXT_ERR_INVALID_ARGUMENT);
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    if (table->language_name == NULL || table->language_name_len == 0u ||
        table->language_name_len > NOVA_EXT_MAX_LANGUAGE_NAME) {
        set_diag_text(host, "invalid language name", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (table->extension_len > NOVA_EXT_MAX_EXTENSION_LENGTH ||
        (table->extension_len > 0u && table->extension == NULL)) {
        set_diag_text(host, "invalid language extension", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (memchr(table->language_name, '\0', table->language_name_len) != NULL) {
        set_diag_text(host, "language name contains embedded NUL", NOVA_EXT_ERR_INVALID_ENCODING);
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    if (table->extension_len > 0u && memchr(table->extension, '\0', table->extension_len) != NULL) {
        set_diag_text(host, "language extension contains embedded NUL", NOVA_EXT_ERR_INVALID_ENCODING);
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    if (table->create == NULL || table->destroy == NULL || table->call == NULL || table->get == NULL ||
        table->set == NULL || table->snapshot == NULL || table->restore == NULL) {
        set_diag_text(host, "missing required v1.0 callback", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        NovaCompatRegisteredLanguageV1X* slot = &host->languages[i];
        if (slot->in_use != 0u) {
            if (slot->name_length == table->language_name_len &&
                memcmp(slot->name, table->language_name, table->language_name_len) == 0) {
                set_diag_text(host, "duplicate language name", NOVA_EXT_ERR_ALREADY_EXISTS);
                return NOVA_EXT_ERR_ALREADY_EXISTS;
            }
        } else if (free_index == NOVA_EXT_MAX_LANGUAGES) {
            free_index = i;
        }
    }
    if (free_index == NOVA_EXT_MAX_LANGUAGES) {
        set_diag_text(host, "language registry full", NOVA_EXT_ERR_OUT_OF_CAPACITY);
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    {
        NovaCompatRegisteredLanguageV1X* slot = &host->languages[free_index];
        size_t max_copy = NovaExt_ClampedPrefixSize(host->table_capacity_bytes, sizeof(slot->table));
        size_t copy_size = NovaExt_ClampedPrefixSize(table->struct_size, max_copy);
        /* Pre-poison slot storage with 0xA5 before zeroing and prefix-copying
         * to catch any missing zero-init of trailing bytes. */
        memset(slot, 0xA5, sizeof(*slot));
        memset(slot, 0, sizeof(*slot));
        slot->in_use = 1u;
        slot->name_length = table->language_name_len;
        memcpy(slot->name, table->language_name, table->language_name_len);
        slot->name[table->language_name_len] = '\0';
        slot->extension_length = table->extension_len;
        if (table->extension_len > 0u) {
            memcpy(slot->extension, table->extension, table->extension_len);
        }
        slot->extension[table->extension_len] = '\0';
        slot->submitted_struct_size = table->struct_size;
        memset(&slot->table, 0, sizeof(slot->table));
        memcpy(&slot->table, table, copy_size);
        slot->table.struct_size = (uint32_t)copy_size;
        slot->table.language_name = slot->name;
        slot->table.extension = slot->extension;
        host->registered_count += 1u;
    }
    host->last_status = NOVA_EXT_OK;
    host->diagnostic[0] = '\0';
    return NOVA_EXT_OK;
}

static NovaProcFn common_v1x_get_proc(const char* proc_name, uint32_t host_minor) {
    if (proc_name == NULL) {
        return NULL;
    }
    if (strcmp(proc_name, "nova_language_register_v1") == 0) {
        return (NovaProcFn)nova_v1x_language_register_v1;
    }
    if (strcmp(proc_name, "nova_value_clone_v1") == 0) {
        return (NovaProcFn)v1x_value_clone;
    }
    if (strcmp(proc_name, "nova_value_release_v1") == 0) {
        return (NovaProcFn)v1x_value_release;
    }
    if (strcmp(proc_name, "nova_report_error_v1") == 0) {
        return (NovaProcFn)v1x_report_error;
    }
    if (strcmp(proc_name, "nova_alloc_v1") == 0) {
        return (NovaProcFn)v1x_alloc;
    }
    if (strcmp(proc_name, "nova_free_v1") == 0) {
        return (NovaProcFn)v1x_free;
    }
    if (strcmp(proc_name, "nova_debug_trace_v1") == 0) {
        return (NovaProcFn)v1x_debug_trace;
    }
    if (host_minor >= NOVA_EXT_ABI_MINOR_V1_1 && strcmp(proc_name, "nova_telemetry_mark_v1_1") == 0) {
        return (NovaProcFn)nova_v1x_telemetry_mark_v1_1;
    }
    if (host_minor >= NOVA_EXT_ABI_MINOR_V1_2 && strcmp(proc_name, "nova_async_fence_v1_2") == 0) {
        return (NovaProcFn)nova_v1x_async_fence_v1_2;
    }
    return NULL;
}

NovaProcFn nova_host_v11_get_proc(const char* proc_name) {
    return common_v1x_get_proc(proc_name, NOVA_EXT_ABI_MINOR_V1_1);
}

NovaProcFn nova_host_v12_get_proc(const char* proc_name) {
    return common_v1x_get_proc(proc_name, NOVA_EXT_ABI_MINOR_V1_2);
}

void NovaCompatHostV1X_Init(NovaCompatHostV1X* host, uint32_t abi_minor) {
    if (host == NULL) {
        return;
    }
    memset(host, 0, sizeof(*host));
    host->magic = NOVA_COMPAT_HOST_MAGIC;
    host->abi_minor = abi_minor;
    if (abi_minor >= NOVA_EXT_ABI_MINOR_V1_2) {
        host->table_capacity_bytes = (uint32_t)sizeof(NovaLanguageTableV1_2);
    } else if (abi_minor >= NOVA_EXT_ABI_MINOR_V1_1) {
        host->table_capacity_bytes = (uint32_t)sizeof(NovaLanguageTableV1_1);
    } else {
        host->table_capacity_bytes = (uint32_t)sizeof(NovaLanguageTableV1);
    }
    host->token_generation = 1u;
    host->session_epoch = 100u;
    host->last_status = NOVA_EXT_OK;
}

NovaCompatTokenV1X* NovaCompatHostV1X_IssueToken(NovaCompatHostV1X* host, NovaCompatTokenV1X* storage) {
    if (host == NULL || storage == NULL || host->magic != NOVA_COMPAT_HOST_MAGIC ||
        host->token_generation == UINT64_MAX) {
        return NULL;
    }
    memset(storage, 0, sizeof(*storage));
    host->token_generation += 1u;
    storage->magic = NOVA_COMPAT_TOKEN_MAGIC;
    storage->host = host;
    storage->generation = host->token_generation;
    host->active_token = storage;
    return storage;
}

void NovaCompatHostV1X_RevokeToken(NovaCompatHostV1X* host, NovaCompatTokenV1X* token) {
    if (host == NULL || token == NULL || host->magic != NOVA_COMPAT_HOST_MAGIC) {
        return;
    }
    if (host->active_token == token) {
        host->active_token = NULL;
    }
    if (token->host == host) {
        token->magic = 0u;
        token->generation = 0u;
        token->host = NULL;
    }
    if (host->token_generation != UINT64_MAX) {
        host->token_generation += 1u;
    }
}

void NovaCompatHostV1X_FillInitInfoV1_1(NovaCompatHostV1X* host, NovaCompatTokenV1X* token,
                                        NovaExtensionInitInfoV1_1* out_info) {
    if (out_info == NULL) {
        return;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->struct_size = (uint32_t)sizeof(NovaExtensionInitInfoV1_1);
    out_info->abi_major = NOVA_EXT_ABI_MAJOR;
    out_info->abi_minor = NOVA_EXT_ABI_MINOR_V1_1;
    out_info->get_proc_address = nova_host_v11_get_proc;
    out_info->library_token = token;
    out_info->host_features = NOVA_HOST_FEAT_V11_TELEMETRY;
    out_info->reserved0 = 0u;
    out_info->host_v11_flags = 0x1100u;
    out_info->reserved_v11 = 0u;
    (void)host;
}

void NovaCompatHostV1X_FillInitInfoV1_2(NovaCompatHostV1X* host, NovaCompatTokenV1X* token,
                                        NovaExtensionInitInfoV1_2* out_info) {
    if (out_info == NULL) {
        return;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->struct_size = (uint32_t)sizeof(NovaExtensionInitInfoV1_2);
    out_info->abi_major = NOVA_EXT_ABI_MAJOR;
    out_info->abi_minor = NOVA_EXT_ABI_MINOR_V1_2;
    out_info->get_proc_address = nova_host_v12_get_proc;
    out_info->library_token = token;
    out_info->host_features = NOVA_HOST_FEAT_V11_TELEMETRY | NOVA_HOST_FEAT_V12_ASYNC_FENCE;
    out_info->reserved0 = 0u;
    out_info->host_v11_flags = 0x1200u;
    out_info->reserved_v11 = 0u;
    out_info->session_epoch = host != NULL ? (uint64_t)host->session_epoch : 0u;
    out_info->reserved_v12_a = 0u;
    out_info->reserved_v12_b = 0u;
}

int32_t NovaCompatHostV1X_InvokeEntry(NovaCompatHostV1X* host, const NovaExtensionInitInfo* info,
                                      NovaExtensionEntryFn entry) {
    NovaCompatHostV1X* token_host = NULL;
    NovaExtensionInitInfo prefix;
    uint32_t declared_size;
    int32_t status;
    if (host == NULL || host->magic != NOVA_COMPAT_HOST_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (info == NULL || entry == NULL) {
        set_diag_text(host, "missing init info or entry", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    declared_size = NovaExt_ReadStructSize(info);
    if (NovaExt_IsStructSizeValid(declared_size, NOVA_EXT_INIT_INFO_REQUIRED_SIZE) == 0u) {
        set_diag_text(host, "init_info struct_size shorter than required prefix", NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    memset(&prefix, 0, sizeof(prefix));
    memcpy(&prefix, info, NovaExt_ClampedPrefixSize(declared_size, sizeof(prefix)));
    if (prefix.abi_major != NOVA_EXT_ABI_MAJOR || prefix.abi_minor > host->abi_minor) {
        set_diag_text(host, "init_info ABI version mismatch", NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if ((prefix.abi_minor >= NOVA_EXT_ABI_MINOR_V1_2 &&
         declared_size < (uint32_t)sizeof(NovaExtensionInitInfoV1_2)) ||
        (prefix.abi_minor >= NOVA_EXT_ABI_MINOR_V1_1 &&
         declared_size < (uint32_t)sizeof(NovaExtensionInitInfoV1_1))) {
        set_diag_text(host, "init_info struct_size shorter than declared minor version", NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (prefix.get_proc_address == NULL) {
        set_diag_text(host, "init_info missing get_proc_address", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = validate_token(prefix.library_token, &token_host);
    if (status != NOVA_EXT_OK || token_host != host) {
        set_diag_text(host, "invalid or revoked library token", NOVA_EXT_ERR_INVALID_TOKEN);
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    if (NovaExtensionInitInfo_ReservedZero(info) == 0u) {
        set_diag_text(host, "init_info reserved0 must be zero", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_1, reserved_v11)) {
        uint32_t reserved_v11 = 0u;
        memcpy(&reserved_v11, ((const unsigned char*)info) + offsetof(NovaExtensionInitInfoV1_1, reserved_v11),
               sizeof(reserved_v11));
        if (reserved_v11 != 0u) {
            set_diag_text(host, "init_info reserved_v11 must be zero", NOVA_EXT_ERR_INVALID_ARGUMENT);
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_2, reserved_v12_a)) {
        uint32_t reserved_v12_a = 0u;
        memcpy(&reserved_v12_a, ((const unsigned char*)info) + offsetof(NovaExtensionInitInfoV1_2, reserved_v12_a),
               sizeof(reserved_v12_a));
        if (reserved_v12_a != 0u) {
            set_diag_text(host, "init_info reserved_v12_a must be zero", NOVA_EXT_ERR_INVALID_ARGUMENT);
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    if (NOVA_EXT_STRUCT_HAS_FIELD(declared_size, NovaExtensionInitInfoV1_2, reserved_v12_b)) {
        uint32_t reserved_v12_b = 0u;
        memcpy(&reserved_v12_b, ((const unsigned char*)info) + offsetof(NovaExtensionInitInfoV1_2, reserved_v12_b),
               sizeof(reserved_v12_b));
        if (reserved_v12_b != 0u) {
            set_diag_text(host, "init_info reserved_v12_b must be zero", NOVA_EXT_ERR_INVALID_ARGUMENT);
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    host->diagnostic[0] = '\0';
    status = entry(info);
    host->last_status = status;
    if (status != NOVA_EXT_OK && host->diagnostic[0] == '\0') {
        set_diag_text(host, "extension entry rejected init", status);
    }
    return status;
}

const NovaLanguageTableV1_2* NovaCompatHostV1X_FindLanguage(const NovaCompatHostV1X* host, const char* name,
                                                            uint32_t name_length) {
    uint32_t i;
    if (host == NULL || host->magic != NOVA_COMPAT_HOST_MAGIC || name == NULL || name_length == 0u) {
        return NULL;
    }
    for (i = 0u; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        const NovaCompatRegisteredLanguageV1X* slot = &host->languages[i];
        if (slot->in_use != 0u && slot->name_length == name_length && memcmp(slot->name, name, name_length) == 0) {
            return &slot->table;
        }
    }
    return NULL;
}

int32_t NovaCompatHostV1X_UnregisterLanguage(NovaCompatHostV1X* host, const char* name, uint32_t name_length) {
    uint32_t i;
    if (host == NULL || host->magic != NOVA_COMPAT_HOST_MAGIC || name == NULL || name_length == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < NOVA_EXT_MAX_LANGUAGES; ++i) {
        NovaCompatRegisteredLanguageV1X* slot = &host->languages[i];
        if (slot->in_use != 0u && slot->name_length == name_length && memcmp(slot->name, name, name_length) == 0) {
            memset(slot, 0, sizeof(*slot));
            host->registered_count -= 1u;
            host->last_status = NOVA_EXT_OK;
            host->diagnostic[0] = '\0';
            return NOVA_EXT_OK;
        }
    }
    set_diag_text(host, "language not found", NOVA_EXT_ERR_NOT_FOUND);
    return NOVA_EXT_ERR_NOT_FOUND;
}
