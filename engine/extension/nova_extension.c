#include "nova_extension_reload.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Internal DoS bounds (keep frozen v1 host/token layouts unchanged). */
#define NOVA_EXT_MAX_INSTANCES 1024u
#define NOVA_EXT_MAX_ALLOC_BYTES (64u * 1024u * 1024u)

/* Serialized owner-thread scopes. Keep all extra state outside the frozen
 * v1 host/token. Entry has no access to prior instances or other hosts. */
typedef struct EntryScope {
    NovaExtensionHost* host;
    uint8_t occupied[NOVA_EXT_MAX_ALLOCATIONS];
    int reported;
    uint32_t effective_abi_minor;
} EntryScope;

typedef struct ExtensionInstance {
    const NovaLanguageTableV1* table;
    void* object;
} ExtensionInstance;

struct NovaExtensionGeneration {
    NovaExtensionHost host;
    NovaExtensionToken token;
    NovaExtensionImage image;
    NovaExtensionLease* leases;
    NovaExtensionGeneration* next;
    NovaExtensionGeneration* previous;
    uint64_t revision;
    uint32_t count;
    int retired;
    int revoked;
    ExtensionInstance* instances;
};

static EntryScope* entry_scope;
static NovaExtensionGeneration* generations;
static NovaExtensionPin* pins;
static NovaExtensionGeneration* callback_generation;

static NovaExtensionGeneration* managed(const NovaExtensionHost* host) {
    NovaExtensionGeneration* g;
    for (g = generations; g != NULL; g = g->next) {
        if (&g->host == host) {
            return g;
        }
    }
    return NULL;
}

static int live_generation(const NovaExtensionGeneration* target) {
    const NovaExtensionGeneration* g;
    for (g = generations; g != NULL; g = g->next) {
        if (g == target) {
            return 1;
        }
    }
    return 0;
}

static int pinned(const NovaExtensionToken* token) {
    NovaExtensionPin* pin;
    for (pin = pins; pin != NULL; pin = pin->next) {
        if (pin->token == token) {
            return 1;
        }
    }
    return 0;
}

static int32_t validate_token(void* library_token, NovaExtensionHost** out_host) {
    NovaExtensionToken* token;
    NovaExtensionHost* host;
    if (library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    token = (NovaExtensionToken*)library_token;
    if (token->magic != NOVA_EXT_TOKEN_MAGIC || token->host == NULL) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    host = token->host;
    if (host->magic != NOVA_EXT_HOST_MAGIC || host->active_token != token ||
        token->generation != host->token_generation) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    if ((entry_scope != NULL && entry_scope->host != host) ||
        (callback_generation != NULL && &callback_generation->host != host)) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (callback_generation == NULL) {
        NovaExtensionGeneration* g = managed(host);
        if (g != NULL && g->retired) {
            return NOVA_EXT_ERR_INVALID_TOKEN;
        }
    }
    if (out_host != NULL) {
        *out_host = host;
    }
    return NOVA_EXT_OK;
}

static void set_diagnostic(NovaExtensionHost* host, const char* message, uint32_t length, int32_t status) {
    uint32_t copy_length = length;
    if (host == NULL) {
        return;
    }
    if ((entry_scope != NULL && (host != entry_scope->host || host->last_status != NOVA_EXT_OK)) ||
        (callback_generation != NULL &&
         (host != &callback_generation->host || host->last_status != NOVA_EXT_OK))) {
        return;
    }
    if (copy_length > NOVA_EXT_DIAGNOSTIC_CAPACITY - 1u) {
        copy_length = NOVA_EXT_DIAGNOSTIC_CAPACITY - 1u;
    }
    if (copy_length > 0u && message != NULL) {
        memcpy(host->diagnostic, message, copy_length);
    }
    host->diagnostic[copy_length] = '\0';
    host->last_status = status;
}

static void set_diagnostic_text(NovaExtensionHost* host, const char* message, int32_t status) {
    if (message == NULL) {
        message = "";
    }
    set_diagnostic(host, message, (uint32_t)strlen(message), status);
}

NovaProcFn nova_extension_host_get_proc(const char* proc_name) {
    if (proc_name == NULL) {
        return NULL;
    }
    if (strcmp(proc_name, "nova_language_register_v1") == 0) {
        return (NovaProcFn)nova_language_register_v1;
    }
    if (strcmp(proc_name, "nova_value_clone_v1") == 0) {
        return (NovaProcFn)nova_value_clone_v1;
    }
    if (strcmp(proc_name, "nova_value_release_v1") == 0) {
        return (NovaProcFn)nova_value_release_v1;
    }
    if (strcmp(proc_name, "nova_report_error_v1") == 0) {
        return (NovaProcFn)nova_report_error_v1;
    }
    if (strcmp(proc_name, "nova_alloc_v1") == 0) {
        return (NovaProcFn)nova_alloc_v1;
    }
    if (strcmp(proc_name, "nova_free_v1") == 0) {
        return (NovaProcFn)nova_free_v1;
    }
    if (strcmp(proc_name, "nova_debug_trace_v1") == 0) {
        return (NovaProcFn)nova_debug_trace_v1;
    }
    return NULL;
}

int32_t nova_language_register_v1(void* library_token, const NovaLanguageTableV1* table) {
    NovaExtensionHost* host = NULL;
    int32_t status = validate_token(library_token, &host);
    uint32_t index;
    uint32_t free_index = NOVA_EXT_MAX_LANGUAGES;
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (entry_scope == NULL && managed(host) != NULL) {
        set_diagnostic_text(host, "managed registration outside entry", NOVA_EXT_ERR_INVALID_STATE);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (host->next_registration_order == UINT64_MAX) {
        set_diagnostic_text(host, "registration order exhausted", NOVA_EXT_ERR_OUT_OF_CAPACITY);
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    if (table == NULL) {
        set_diagnostic_text(host, "language table is null", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (table->struct_size < NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE) {
        set_diagnostic_text(host, "language table struct_size is shorter than required prefix",
                            NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (table->abi_major != NOVA_EXT_ABI_MAJOR) {
        set_diagnostic_text(host, "language table ABI major mismatch", NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    {
        uint32_t allowed_minor = entry_scope != NULL ? entry_scope->effective_abi_minor : NOVA_EXT_ABI_MINOR;
        if (table->abi_minor > allowed_minor) {
            set_diagnostic_text(host, "host ABI minor is lower than language table requires",
                                NOVA_EXT_ERR_ABI_MISMATCH);
            return NOVA_EXT_ERR_ABI_MISMATCH;
        }
    }
    if (table->language_name == NULL || table->language_name_len == 0u ||
        table->language_name_len > NOVA_EXT_MAX_LANGUAGE_NAME) {
        set_diagnostic_text(host, "language name is missing or too long", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (table->extension_len > NOVA_EXT_MAX_EXTENSION_LENGTH ||
        (table->extension_len > 0u && table->extension == NULL)) {
        set_diagnostic_text(host, "language extension is missing or too long", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (table->create == NULL || table->destroy == NULL || table->call == NULL || table->get == NULL ||
        table->set == NULL || table->snapshot == NULL || table->restore == NULL) {
        set_diagnostic_text(host, "language table is missing a required callback", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (memchr(table->language_name, '\0', table->language_name_len) != NULL) {
        set_diagnostic_text(host, "language name contains embedded NUL", NOVA_EXT_ERR_INVALID_ENCODING);
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    if (table->extension_len > 0u && memchr(table->extension, '\0', table->extension_len) != NULL) {
        set_diagnostic_text(host, "language extension contains embedded NUL", NOVA_EXT_ERR_INVALID_ENCODING);
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    for (index = 0; index < NOVA_EXT_MAX_LANGUAGES; ++index) {
        NovaRegisteredLanguage* slot = &host->languages[index];
        if (slot->in_use != 0u) {
            if (slot->name_length == table->language_name_len &&
                memcmp(slot->name, table->language_name, table->language_name_len) == 0) {
                set_diagnostic_text(host, "duplicate language name", NOVA_EXT_ERR_ALREADY_EXISTS);
                return NOVA_EXT_ERR_ALREADY_EXISTS;
            }
        } else if (free_index == NOVA_EXT_MAX_LANGUAGES) {
            free_index = index;
        }
    }
    if (free_index == NOVA_EXT_MAX_LANGUAGES) {
        set_diagnostic_text(host, "language registry is full", NOVA_EXT_ERR_OUT_OF_CAPACITY);
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    {
        NovaRegisteredLanguage* slot = &host->languages[free_index];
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
        {
            size_t copy_size = (size_t)table->struct_size;
            if (copy_size > sizeof(slot->table)) {
                copy_size = sizeof(slot->table);
            }
            memset(&slot->table, 0, sizeof(slot->table));
            memcpy(&slot->table, table, copy_size);
            slot->table.struct_size = (uint32_t)copy_size;
        }
        slot->table.language_name = slot->name;
        slot->table.extension = slot->extension;
        slot->registration_order = host->next_registration_order;
        host->next_registration_order += 1u;
        host->registered_count += 1u;
    }
    NovaExtensionHost_ClearDiagnostic(host);
    return NOVA_EXT_OK;
}

int32_t nova_value_clone_v1(void* library_token, NovaValue* dst, const NovaValue* src) {
    NovaExtensionHost* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (dst == NULL || src == NULL || src->kind > NOVA_VALUE_KIND_STRING ||
        (src->kind == NOVA_VALUE_KIND_STRING && src->string_length > 0u && src->string_data == NULL)) {
        set_diagnostic_text(host, "invalid value clone arguments", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    *dst = *src;
    return NOVA_EXT_OK;
}

int32_t nova_value_release_v1(void* library_token, NovaValue* value) {
    NovaExtensionHost* host = NULL;
    int32_t status = validate_token(library_token, &host);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (value == NULL) {
        set_diagnostic_text(host, "invalid value release argument", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(value, 0, sizeof(*value));
    return NOVA_EXT_OK;
}

int32_t nova_report_error_v1(void* library_token, const char* utf8, uint32_t len, int32_t status) {
    NovaExtensionHost* host = NULL;
    int32_t token_status = validate_token(library_token, &host);
    if (token_status != NOVA_EXT_OK) {
        return token_status;
    }
    if (len > 0u && utf8 == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    /* Keep the first failure. The first matching plugin report may add
     * context to a host error (e.g. the name of the rejected language). */
    if (entry_scope != NULL && !entry_scope->reported && status != NOVA_EXT_OK) {
        entry_scope->reported = 1;
        if (host->last_status == status && len != 0u) {
            size_t used = strlen(host->diagnostic);
            size_t remain = sizeof(host->diagnostic) - used - 1u;
            if (remain > 1u) {
                size_t n = len < remain - 1u ? len : remain - 1u;
                host->diagnostic[used++] = ' ';
                memcpy(host->diagnostic + used, utf8, n);
                host->diagnostic[used + n] = '\0';
            }
        }
    }
    set_diagnostic(host, utf8, len, status);
    return NOVA_EXT_OK;
}

int32_t nova_alloc_v1(void* library_token, uint32_t owner_domain, uint32_t size_bytes, uint32_t alignment,
                      void** out_ptr) {
    NovaExtensionHost* host = NULL;
    int32_t status = validate_token(library_token, &host);
    uint32_t index;
    uint32_t slot_index = NOVA_EXT_MAX_ALLOCATIONS;
    uint64_t total;
    void* base;
    uintptr_t aligned;
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (callback_generation != NULL && callback_generation->retired) {
        set_diagnostic_text(host, "allocation during retirement", NOVA_EXT_ERR_INVALID_STATE);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (out_ptr == NULL || owner_domain == 0u || size_bytes == 0u || alignment == 0u ||
        (alignment & (alignment - 1u)) != 0u || alignment > 65536u) {
        set_diagnostic_text(host, "invalid allocation arguments", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (index = 0; index < NOVA_EXT_MAX_ALLOCATIONS; ++index) {
        if (host->allocations[index].in_use == 0u) {
            slot_index = index;
            break;
        }
    }
    if (slot_index == NOVA_EXT_MAX_ALLOCATIONS) {
        set_diagnostic_text(host, "host allocation table is full", NOVA_EXT_ERR_OUT_OF_CAPACITY);
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    total = (uint64_t)size_bytes + (uint64_t)alignment - 1u;
    if (total > (uint64_t)SIZE_MAX || size_bytes > NOVA_EXT_MAX_ALLOC_BYTES ||
        size_bytes > NOVA_EXT_MAX_ALLOC_BYTES - host->active_alloc_bytes) {
        set_diagnostic_text(host, "allocation size overflow or exceeds host budget", NOVA_EXT_ERR_OUT_OF_MEMORY);
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    base = malloc((size_t)total);
    if (base == NULL) {
        set_diagnostic_text(host, "host allocation failed", NOVA_EXT_ERR_OUT_OF_MEMORY);
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    aligned = ((uintptr_t)base + (uintptr_t)alignment - 1u) & ~((uintptr_t)alignment - 1u);
    host->allocations[slot_index].in_use = 1u;
    host->allocations[slot_index].owner_domain = owner_domain;
    host->allocations[slot_index].size_bytes = size_bytes;
    host->allocations[slot_index].alignment = alignment;
    host->allocations[slot_index].user_ptr = (void*)aligned;
    host->allocations[slot_index].base_ptr = base;
    host->active_alloc_count += 1u;
    host->active_alloc_bytes += size_bytes;
    *out_ptr = (void*)aligned;
    return NOVA_EXT_OK;
}

int32_t nova_free_v1(void* library_token, uint32_t caller_domain, void* ptr) {
    NovaExtensionHost* host = NULL;
    int32_t status = validate_token(library_token, &host);
    uint32_t index;
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (ptr == NULL || caller_domain == 0u) {
        set_diagnostic_text(host, "invalid free arguments", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (index = 0; index < NOVA_EXT_MAX_ALLOCATIONS; ++index) {
        NovaLanguageAllocation* allocation = &host->allocations[index];
        if (allocation->in_use != 0u && allocation->user_ptr == ptr) {
            if (entry_scope != NULL && entry_scope->occupied[index]) {
                set_diagnostic_text(host, "entry cannot free prior allocation", NOVA_EXT_ERR_INVALID_STATE);
                return NOVA_EXT_ERR_INVALID_STATE;
            }
            if (allocation->owner_domain != caller_domain) {
                set_diagnostic_text(host, "cross-domain free rejected", NOVA_EXT_ERR_CROSS_DOMAIN);
                return NOVA_EXT_ERR_CROSS_DOMAIN;
            }
            host->active_alloc_count -= 1u;
            host->active_alloc_bytes -= allocation->size_bytes;
            free(allocation->base_ptr);
            memset(allocation, 0, sizeof(*allocation));
            return NOVA_EXT_OK;
        }
    }
    set_diagnostic_text(host, "unknown or already freed allocation", NOVA_EXT_ERR_INVALID_ARGUMENT);
    return NOVA_EXT_ERR_INVALID_ARGUMENT;
}

void nova_debug_trace_v1(void* library_token, const char* utf8, uint32_t len) {
    NovaExtensionHost* host = NULL;
    (void)utf8;
    (void)len;
    if (validate_token(library_token, &host) == NOVA_EXT_OK) {
        host->trace_count += 1u;
    }
}

void NovaExtensionHost_Init(NovaExtensionHost* host) {
    if (host == NULL || entry_scope != NULL || callback_generation != NULL || managed(host) != NULL) {
        return;
    }
    memset(host, 0, sizeof(*host));
    host->magic = NOVA_EXT_HOST_MAGIC;
    host->token_generation = 1u;
    host->active_token = NULL;
    host->last_status = NOVA_EXT_OK;
    host->diagnostic[0] = '\0';
}

NovaExtensionToken* NovaExtensionHost_IssueToken(NovaExtensionHost* host, NovaExtensionToken* storage) {
    if (host == NULL || storage == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return NULL;
    }
    if (entry_scope != NULL || callback_generation != NULL || host->active_token == storage ||
        managed(host) != NULL || pinned(storage) || host->token_generation == UINT64_MAX) {
        return NULL;
    }
    {
        NovaExtensionGeneration* g;
        for (g = generations; g != NULL; g = g->next) {
            if (&g->token == storage) {
                return NULL;
            }
        }
    }
    memset(storage, 0, sizeof(*storage));
    host->token_generation += 1u;
    storage->magic = NOVA_EXT_TOKEN_MAGIC;
    storage->host = host;
    storage->generation = host->token_generation;
    host->active_token = storage;
    return storage;
}

static void revoke_token(NovaExtensionHost* host, NovaExtensionToken* token) {
    int was_active = 0;
    if (host == NULL || token == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return;
    }
    if (host->active_token == token) {
        host->active_token = NULL;
        was_active = 1;
    }
    if (token->host == host) {
        token->magic = 0;
        token->generation = 0;
        token->host = NULL;
    }
    if (was_active != 0 && host->token_generation != UINT64_MAX) {
        host->token_generation += 1u;
    }
}

void NovaExtensionHost_RevokeToken(NovaExtensionHost* host, NovaExtensionToken* token) {
    if (entry_scope == NULL && callback_generation == NULL && managed(host) == NULL) {
        revoke_token(host, token);
    }
}

void NovaExtensionHost_FillInitInfo(NovaExtensionHost* host, NovaExtensionToken* token,
                                    NovaExtensionInitInfo* out_info) {
    if (out_info == NULL) {
        return;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->struct_size = (uint32_t)sizeof(NovaExtensionInitInfo);
    out_info->abi_major = NOVA_EXT_ABI_MAJOR;
    out_info->abi_minor = NOVA_EXT_ABI_MINOR;
    out_info->get_proc_address = nova_extension_host_get_proc;
    out_info->library_token = host != NULL && host->active_token == token ? token : NULL;
    out_info->host_features = 0u;
    out_info->reserved0 = 0u;
}

static int32_t invoke_entry_internal(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                     NovaExtensionEntryFn entry, uint32_t effective_abi_minor) {
    NovaExtensionHost* token_host = NULL;
    uint64_t order_watermark;
    EntryScope scope;
    NovaExtensionInitInfo prefix;
    uint32_t index;
    int32_t status;
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (entry_scope != NULL || callback_generation != NULL || managed(host) != NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (info == NULL || entry == NULL) {
        set_diagnostic_text(host, "missing init info or entry function", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        set_diagnostic_text(host, "init_info struct_size is shorter than required prefix",
                            NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (info->abi_major != NOVA_EXT_ABI_MAJOR) {
        set_diagnostic_text(host, "init_info ABI major mismatch", NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (info->abi_minor > effective_abi_minor) {
        set_diagnostic_text(host, "init_info ABI minor exceeds host minor", NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (info->get_proc_address == NULL) {
        set_diagnostic_text(host, "init_info missing get_proc_address", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = info->library_token == host->active_token ? validate_token(info->library_token, &token_host)
                                                       : NOVA_EXT_ERR_INVALID_TOKEN;
    if (status != NOVA_EXT_OK || token_host != host) {
        set_diagnostic_text(host, "invalid or revoked library token", NOVA_EXT_ERR_INVALID_TOKEN);
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }

    order_watermark = host->next_registration_order;
    scope.host = host;
    scope.reported = 0;
    scope.effective_abi_minor = effective_abi_minor;
    for (index = 0; index < NOVA_EXT_MAX_ALLOCATIONS; ++index) {
        scope.occupied[index] = (uint8_t)(host->allocations[index].in_use != 0u);
    }

    NovaExtensionHost_ClearDiagnostic(host);
    memset(&prefix, 0, sizeof(prefix));
    memcpy(&prefix, info, info->struct_size < sizeof(prefix) ? info->struct_size : sizeof(prefix));
    if (prefix.struct_size > sizeof(prefix)) {
        prefix.struct_size = (uint32_t)sizeof(prefix);
    }
    entry_scope = &scope;
    status = entry(&prefix);
    entry_scope = NULL;
    if (host->last_status != NOVA_EXT_OK) {
        status = host->last_status;
    }
    if (status != NOVA_EXT_OK) {
        for (index = NOVA_EXT_MAX_ALLOCATIONS; index-- > 0u;) {
            NovaLanguageAllocation* allocation = &host->allocations[index];
            if (allocation->in_use && !scope.occupied[index]) {
                (void)nova_free_v1(host->active_token, allocation->owner_domain, allocation->user_ptr);
            }
        }
        for (index = 0; index < NOVA_EXT_MAX_LANGUAGES; ++index) {
            NovaRegisteredLanguage* slot = &host->languages[index];
            if (slot->in_use && slot->registration_order >= order_watermark) {
                memset(slot, 0, sizeof(*slot));
                host->registered_count -= 1u;
            }
        }
        host->next_registration_order = order_watermark;
    }
    host->last_status = status;
    if (status != NOVA_EXT_OK && host->diagnostic[0] == '\0') {
        set_diagnostic_text(host, "extension entry rejected init", status);
    }
    return status;
}

int32_t NovaExtensionHost_InvokeEntry(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                      NovaExtensionEntryFn entry) {
    return invoke_entry_internal(host, info, entry, NOVA_EXT_ABI_MINOR);
}

int32_t NovaExtensionHost_QueryProc(NovaExtensionHost* host, const char* proc_name, NovaProcFn* out_proc) {
    NovaProcFn resolved;
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC || proc_name == NULL || out_proc == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    resolved = nova_extension_host_get_proc(proc_name);
    if (resolved == NULL) {
        char message[NOVA_EXT_DIAGNOSTIC_CAPACITY];
        snprintf(message, sizeof(message), "missing host symbol: %s", proc_name);
        set_diagnostic_text(host, message, NOVA_EXT_ERR_MISSING_SYMBOL);
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    *out_proc = resolved;
    return NOVA_EXT_OK;
}

static const NovaLanguageTableV1* find_language(const NovaExtensionHost* host, const char* name,
                                                         uint32_t name_length) {
    uint32_t index;
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC || name == NULL || name_length == 0u) {
        return NULL;
    }
    for (index = 0; index < NOVA_EXT_MAX_LANGUAGES; ++index) {
        const NovaRegisteredLanguage* slot = &host->languages[index];
        if (slot->in_use != 0u && slot->name_length == name_length &&
            memcmp(slot->name, name, name_length) == 0) {
            return &slot->table;
        }
    }
    return NULL;
}

const NovaLanguageTableV1* NovaExtensionHost_FindLanguage(const NovaExtensionHost* host, const char* name,
                                                         uint32_t name_length) {
    if (entry_scope != NULL || callback_generation != NULL || managed(host) != NULL) {
        return NULL;
    }
    return find_language(host, name, name_length);
}

static int32_t unregister_language(NovaExtensionHost* host, const char* name, uint32_t name_length) {
    uint32_t index;
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC || name == NULL || name_length == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (index = 0; index < NOVA_EXT_MAX_LANGUAGES; ++index) {
        NovaRegisteredLanguage* slot = &host->languages[index];
        if (slot->in_use != 0u && slot->name_length == name_length &&
            memcmp(slot->name, name, name_length) == 0) {
            memset(slot, 0, sizeof(*slot));
            host->registered_count -= 1u;
            host->last_status = NOVA_EXT_OK;
            host->diagnostic[0] = '\0';
            return NOVA_EXT_OK;
        }
    }
    set_diagnostic_text(host, "language not found", NOVA_EXT_ERR_NOT_FOUND);
    return NOVA_EXT_ERR_NOT_FOUND;
}

int32_t NovaExtensionHost_UnregisterLanguage(NovaExtensionHost* host, const char* name, uint32_t name_length) {
    if (entry_scope != NULL || callback_generation != NULL || managed(host) != NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    return unregister_language(host, name, name_length);
}

const char* NovaExtensionHost_Diagnostic(const NovaExtensionHost* host) {
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return "";
    }
    return host->diagnostic;
}

void NovaExtensionHost_ClearDiagnostic(NovaExtensionHost* host) {
    if (host != NULL && host->magic == NOVA_EXT_HOST_MAGIC && entry_scope == NULL && callback_generation == NULL) {
        host->diagnostic[0] = '\0';
        host->last_status = NOVA_EXT_OK;
    }
}

uint32_t NovaExtensionHost_ActiveAllocCount(const NovaExtensionHost* host) {
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return 0u;
    }
    return host->active_alloc_count;
}

uint32_t NovaExtensionHost_ActiveAllocBytes(const NovaExtensionHost* host) {
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return 0u;
    }
    return host->active_alloc_bytes;
}

uint32_t NovaExtensionHost_TraceCount(const NovaExtensionHost* host) {
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return 0u;
    }
    return host->trace_count;
}

NovaExtensionToken* NovaExtensionHost_ActiveToken(NovaExtensionHost* host) {
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        return NULL;
    }
    return host->active_token;
}

/* C21: admission, commit and reclamation are deliberately separate. No
 * plugin callback, allocation or cleanup runs inside Publish. */
static int in_callback(void) {
    return entry_scope != NULL || callback_generation != NULL;
}

int32_t NovaExtension_Pin(NovaExtensionToken* token, NovaExtensionPin* pin) {
    if (pin == NULL || pin->token != NULL || in_callback()) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (validate_token(token, NULL) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_TOKEN;
    }
    pin->token = token;
    pin->next = pins;
    pins = pin;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Unpin(NovaExtensionPin* pin) {
    NovaExtensionPin** link = &pins;
    if (pin == NULL || in_callback()) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    while (*link != NULL && *link != pin) {
        link = &(*link)->next;
    }
    if (*link == NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    *link = pin->next;
    memset(pin, 0, sizeof(*pin));
    return NOVA_EXT_OK;
}

static const char* identity_error(const NovaExtensionIdentity* host, const NovaExtensionIdentity* plugin) {
    if (host->major != plugin->major) {
        return "NOVA_GEN_API_MAJOR";
    }
    if (host->minor < plugin->minor) {
        return "NOVA_GEN_API_MINOR";
    }
    if (host->schema_version != plugin->schema_version) {
        return "NOVA_GEN_SCHEMA_VERSION";
    }
    if (host->sha256[64] != '\0' || strspn(host->sha256, "0123456789abcdef") != 64u ||
        memcmp(host->sha256, plugin->sha256, sizeof(host->sha256)) != 0) {
        return "NOVA_GEN_API_SCHEMA_SHA256";
    }
    return NULL;
}

static int32_t prepare_instances(NovaExtensionGeneration* g, const NovaExtensionState* states, uint32_t count) {
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const NovaExtensionState* state = &states[i];
        ExtensionInstance* item = &g->instances[i];
        const NovaLanguageTableV1* table = find_language(&g->host, state->language, state->language_length);
        int32_t status = NOVA_EXT_OK;
        if (table == NULL) {
            return NOVA_EXT_ERR_NOT_FOUND;
        }
        callback_generation = g;
        item->table = table;
        item->object = table->create(table->user_data);
        if (item->object == NULL) {
            status = NOVA_EXT_ERR_OUT_OF_MEMORY;
        } else {
            /* Include the failing restore itself in reverse destruction. */
            g->count++;
            if (state->bytes != NULL && g->host.last_status == NOVA_EXT_OK) {
                status = table->restore(item->object, table->user_data, state->bytes, state->size);
            }
        }
        callback_generation = NULL;
        if (g->host.last_status != NOVA_EXT_OK) {
            return g->host.last_status;
        }
        if (status != NOVA_EXT_OK) {
            return status;
        }
    }
    return NOVA_EXT_OK;
}

static int32_t prepare_generation_internal(NovaExtensionSlot* slot, const NovaExtensionIdentity* host,
                                           NovaExtensionImage* image, const NovaExtensionState* states,
                                           uint32_t count, uint64_t baseline, uint32_t effective_abi_minor,
                                           uint32_t negotiated_features) {
    NovaExtensionGeneration* g;
    NovaExtensionInitInfo info;
    const char* error;
    int32_t status;
    uint32_t i;
    if (slot == NULL || host == NULL || image == NULL || image->entry == NULL || image->library == NULL ||
        (count != 0u && states == NULL)) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (in_callback() || slot->stopped || slot->candidate || slot->retired || slot->revision == UINT64_MAX) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    for (g = generations; g != NULL; g = g->next) {
        /* A static entry may keep module-wide user_data. A second library
         * handle alone does not isolate that storage. */
        if (g->image.library == image->library || g->image.entry == image->entry) {
            return NOVA_EXT_ERR_INVALID_STATE;
        }
    }
    slot->diagnostic[0] = '\0';
    error = identity_error(host, &image->identity);
    if (error != NULL) {
        snprintf(slot->diagnostic, sizeof(slot->diagnostic), "incompatible %s", error);
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (count > NOVA_EXT_MAX_INSTANCES) {
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    if (count != 0u && sizeof(ExtensionInstance) > SIZE_MAX / (size_t)count) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    for (i = 0; i < count; ++i) {
        if (states[i].language == NULL || states[i].language_length == 0u ||
            (states[i].bytes == NULL && states[i].size != 0u)) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    g = (NovaExtensionGeneration*)calloc(1u, sizeof(*g));
    if (g == NULL) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    if (count != 0u) {
        g->instances = (ExtensionInstance*)calloc((size_t)count, sizeof(ExtensionInstance));
        if (g->instances == NULL) {
            free(g);
            return NOVA_EXT_ERR_OUT_OF_MEMORY;
        }
    }
    NovaExtensionHost_Init(&g->host);
    g->previous = slot->active;
    g->revision = slot->revision;
    g->image = *image;
    if (NovaExtensionHost_IssueToken(&g->host, &g->token) == NULL) {
        free(g->instances);
        free(g);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    image->library = NULL;
    NovaExtensionHost_FillInitInfo(&g->host, &g->token, &info);
    info.abi_minor = effective_abi_minor;
    info.host_features = negotiated_features;
    status = invoke_entry_internal(&g->host, &info, g->image.entry, effective_abi_minor);
    g->next = generations;
    generations = g;
    if (status == NOVA_EXT_OK && g->host.registered_count == 0u) {
        status = NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    if (status == NOVA_EXT_OK) {
        status = prepare_instances(g, states, count);
    }
    if (status != NOVA_EXT_OK) {
        const char* detail = NovaExtensionHost_Diagnostic(&g->host);
        int prefix = snprintf(slot->diagnostic, sizeof(slot->diagnostic), "prepare status %d after %u creates: ",
                              (int)status, (unsigned)g->count);
        if (prefix > 0 && (size_t)prefix < sizeof(slot->diagnostic)) {
            /* Keep the status and count intact. Fit the detail without splitting UTF-8. */
            size_t room = sizeof(slot->diagnostic) - (size_t)prefix - 1u;
            size_t n = strlen(detail);
            if (n > room) {
                n = room;
                while (n != 0u && ((unsigned char)detail[n] & 0xc0u) == 0x80u) {
                    --n;
                }
            }
            memcpy(slot->diagnostic + prefix, detail, n);
            slot->diagnostic[(size_t)prefix + n] = '\0';
        }
        g->retired = 1;
        slot->retired = g;
        (void)NovaExtension_Cleanup(slot);
        return status;
    }
    slot->baseline = baseline;
    slot->candidate = g;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Prepare(NovaExtensionSlot* slot, const NovaExtensionIdentity* host,
                              NovaExtensionImage* image, const NovaExtensionState* states,
                              uint32_t count, uint64_t baseline) {
    return prepare_generation_internal(slot, host, image, states, count, baseline, NOVA_EXT_ABI_MINOR, 0u);
}

int32_t NovaExtension_Acquire(NovaExtensionSlot* slot, uint32_t index, NovaExtensionLease* lease) {
    NovaExtensionGeneration* g;
    if (slot == NULL || lease == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    g = slot->active;
    if (in_callback() || slot->stopped || g == NULL || lease->generation != NULL || g->retired ||
        validate_token(&g->token, NULL) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (index >= g->count) {
        return NOVA_EXT_ERR_NOT_FOUND;
    }
    lease->generation = g;
    lease->table = g->instances[index].table;
    lease->instance = g->instances[index].object;
    lease->token = &g->token;
    lease->next = g->leases;
    g->leases = lease;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Return(NovaExtensionLease* lease) {
    NovaExtensionLease** link;
    if (lease == NULL || lease->generation == NULL || in_callback() || !live_generation(lease->generation)) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    link = &lease->generation->leases;
    while (*link != NULL && *link != lease) {
        link = &(*link)->next;
    }
    if (*link == NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    *link = lease->next;
    memset(lease, 0, sizeof(*lease));
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Stop(NovaExtensionSlot* slot) {
    if (slot == NULL || in_callback() || slot->retired != NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    slot->stopped = 1u;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Drain(const NovaExtensionSlot* slot) {
    if (slot == NULL || in_callback() || !slot->stopped || (slot->active && slot->active->leases)) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Publish(NovaExtensionSlot* slot, uint64_t baseline) {
    NovaExtensionGeneration* g;
    if (NovaExtension_Drain(slot) != NOVA_EXT_OK || slot->retired || slot->candidate == NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    g = slot->candidate;
    if (slot->baseline != baseline || g->previous != slot->active || g->revision != slot->revision ||
        validate_token(&g->token, NULL) != NOVA_EXT_OK ||
        (slot->active && validate_token(&slot->active->token, NULL) != NOVA_EXT_OK)) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    slot->retired = slot->active;
    if (slot->retired) {
        slot->retired->retired = 1;
    }
    slot->active = g;
    g->previous = NULL;
    slot->candidate = NULL;
    slot->revision++;
    slot->stopped = 0u;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Abort(NovaExtensionSlot* slot) {
    if (slot == NULL || in_callback() || slot->candidate == NULL || slot->retired) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    slot->retired = slot->candidate;
    slot->retired->retired = 1;
    slot->candidate = NULL;
    slot->stopped = 0u;
    return NovaExtension_Cleanup(slot);
}

static int32_t retire_generation(NovaExtensionGeneration* g) {
    NovaExtensionHost* host = &g->host;
    uint32_t i;
    int32_t status;
    if (g->leases != NULL || !g->retired) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (!g->revoked) {
        if (host->active_token != &g->token || g->token.host != host ||
            g->token.magic != NOVA_EXT_TOKEN_MAGIC || host->magic != NOVA_EXT_HOST_MAGIC ||
            g->token.generation != host->token_generation) {
            return NOVA_EXT_ERR_INVALID_TOKEN;
        }
        while (g->count != 0u) {
            ExtensionInstance* item = &g->instances[--g->count];
            NovaExtensionHost_ClearDiagnostic(host);
            callback_generation = g;
            /* v1 destroy consumes the instance unconditionally (void).
             * Never replay it, even if it reported an error to the host. */
            item->table->destroy(item->object, item->table->user_data);
            callback_generation = NULL;
            if (host->last_status != NOVA_EXT_OK) {
                return host->last_status;
            }
        }
        NovaExtensionHost_ClearDiagnostic(host);
        for (i = NOVA_EXT_MAX_ALLOCATIONS; i-- > 0u;) {
            NovaLanguageAllocation* a = &host->allocations[i];
            if (a->in_use) {
                callback_generation = g;
                status = nova_free_v1(&g->token, a->owner_domain, a->user_ptr);
                callback_generation = NULL;
                if (status != NOVA_EXT_OK) {
                    return status;
                }
            }
        }
        if (host->active_alloc_count || host->active_alloc_bytes) {
            return NOVA_EXT_ERR_INVALID_STATE;
        }
        for (i = NOVA_EXT_MAX_LANGUAGES; i-- > 0u;) {
            NovaRegisteredLanguage* lang = &host->languages[i];
            if (lang->in_use) {
                status = unregister_language(host, lang->name, lang->name_length);
                if (status != NOVA_EXT_OK) {
                    return status;
                }
            }
        }
        if (host->registered_count) {
            return NOVA_EXT_ERR_INVALID_STATE;
        }
        revoke_token(host, &g->token);
        g->revoked = 1;
    }
    if (pinned(&g->token)) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (g->image.release != NULL) {
        callback_generation = g;
        status = g->image.release(g->image.library);
        callback_generation = NULL;
        if (status != NOVA_EXT_OK) {
            return status;
        }
    }
    return NOVA_EXT_OK;
}

int32_t NovaExtension_Cleanup(NovaExtensionSlot* slot) {
    NovaExtensionGeneration** link;
    NovaExtensionGeneration* g;
    if (slot == NULL || in_callback()) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    g = slot->retired;
    if (g == NULL) {
        return NOVA_EXT_OK;
    }
    slot->cleanup_status = retire_generation(g);
    if (slot->cleanup_status == NOVA_EXT_OK) {
        link = &generations;
        while (*link != NULL && *link != g) {
            link = &(*link)->next;
        }
        if (*link != NULL) {
            *link = g->next;
        }
        slot->retired = NULL;
        free(g->instances);
        free(g);
    }
    return slot->cleanup_status;
}

int32_t NovaExtension_Unload(NovaExtensionSlot* slot) {
    if (slot == NULL || slot->candidate || NovaExtension_Stop(slot) != NOVA_EXT_OK ||
        NovaExtension_Drain(slot) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    slot->retired = slot->active;
    if (slot->retired) {
        slot->retired->retired = 1;
    }
    slot->active = NULL;
    slot->stopped = 0u;
    return NovaExtension_Cleanup(slot);
}

/* ---- C21 Structured capability & ABI-version range negotiation ---- */

static void copy_diag_buffer(char* dst, uint32_t capacity, const char* text) {
    size_t len;
    if (dst == NULL || capacity == 0u) {
        return;
    }
    if (text == NULL) {
        dst[0] = '\0';
        return;
    }
    len = strlen(text);
    if (len >= (size_t)capacity) {
        len = (size_t)capacity - 1u;
    }
    if (len > 0u) {
        memcpy(dst, text, len);
    }
    dst[len] = '\0';
}

static int compare_abi_version(NovaAbiVersion left, NovaAbiVersion right) {
    if (left.major < right.major) {
        return -1;
    }
    if (left.major > right.major) {
        return 1;
    }
    if (left.minor < right.minor) {
        return -1;
    }
    if (left.minor > right.minor) {
        return 1;
    }
    return 0;
}

void NovaExtensionHost_FillDefaultProfile(NovaExtensionHostProfile* out_profile) {
    if (out_profile == NULL) {
        return;
    }
    memset(out_profile, 0, sizeof(*out_profile));
    out_profile->struct_size = (uint32_t)sizeof(NovaExtensionHostProfile);
    out_profile->host_abi.major = NOVA_EXT_ABI_MAJOR;
    out_profile->host_abi.minor = NOVA_EXT_ABI_MINOR;
    out_profile->host_capabilities = NOVA_HOST_CAP_DEFAULT_MASK;
    out_profile->optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS | NOVA_EXT_OPT_FEAT_STRICT_SANDBOX;
}

int32_t NovaExtension_NegotiateContract(const NovaExtensionHostProfile* host_profile,
                                        const NovaPluginContract* plugin_contract,
                                        NovaNegotiationResult* out_result) {
    NovaNegotiationResult local;
    uint32_t missing;
    memset(&local, 0, sizeof(local));
    if (host_profile == NULL || plugin_contract == NULL) {
        local.status = NOVA_EXT_ERR_INVALID_ARGUMENT;
        copy_diag_buffer(local.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "missing host profile or plugin contract");
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    if (host_profile->struct_size < NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE) {
        local.status = NOVA_EXT_ERR_SHORT_STRUCT;
        copy_diag_buffer(local.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "host profile struct_size is shorter than required prefix");
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    if (plugin_contract->struct_size < NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE) {
        local.status = NOVA_EXT_ERR_SHORT_STRUCT;
        copy_diag_buffer(local.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "plugin contract struct_size is shorter than required prefix");
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    if (compare_abi_version(plugin_contract->min_host_abi, plugin_contract->max_host_abi) > 0) {
        local.status = NOVA_EXT_ERR_INVALID_ARGUMENT;
        snprintf(local.diagnostic, sizeof(local.diagnostic),
                 "invalid plugin ABI range: min %u.%u exceeds max %u.%u",
                 (unsigned)plugin_contract->min_host_abi.major,
                 (unsigned)plugin_contract->min_host_abi.minor,
                 (unsigned)plugin_contract->max_host_abi.major,
                 (unsigned)plugin_contract->max_host_abi.minor);
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    if (host_profile->host_abi.major < plugin_contract->min_host_abi.major ||
        host_profile->host_abi.major > plugin_contract->max_host_abi.major) {
        local.status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        snprintf(local.diagnostic, sizeof(local.diagnostic),
                 "ABI major mismatch: host %u.%u outside plugin [%u.%u, %u.%u]",
                 (unsigned)host_profile->host_abi.major, (unsigned)host_profile->host_abi.minor,
                 (unsigned)plugin_contract->min_host_abi.major,
                 (unsigned)plugin_contract->min_host_abi.minor,
                 (unsigned)plugin_contract->max_host_abi.major,
                 (unsigned)plugin_contract->max_host_abi.minor);
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    if (compare_abi_version(host_profile->host_abi, plugin_contract->min_host_abi) < 0 ||
        compare_abi_version(host_profile->host_abi, plugin_contract->max_host_abi) > 0) {
        local.status = NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED;
        snprintf(local.diagnostic, sizeof(local.diagnostic),
                 "host ABI %u.%u outside supported plugin range [%u.%u, %u.%u]",
                 (unsigned)host_profile->host_abi.major, (unsigned)host_profile->host_abi.minor,
                 (unsigned)plugin_contract->min_host_abi.major,
                 (unsigned)plugin_contract->min_host_abi.minor,
                 (unsigned)plugin_contract->max_host_abi.major,
                 (unsigned)plugin_contract->max_host_abi.minor);
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    missing = plugin_contract->required_capabilities & ~host_profile->host_capabilities;
    if (missing != 0u) {
        local.status = NOVA_EXT_ERR_CAPABILITY_MISSING;
        local.missing_capabilities = missing;
        snprintf(local.diagnostic, sizeof(local.diagnostic),
                 "missing required host capabilities: mask=0x%08x", (unsigned)missing);
        if (out_result != NULL) {
            *out_result = local;
        }
        return local.status;
    }
    local.status = NOVA_EXT_OK;
    local.negotiated_abi = host_profile->host_abi;
    local.missing_capabilities = 0u;
    local.negotiated_optional_features = host_profile->optional_features & plugin_contract->optional_features;
    local.diagnostic[0] = '\0';
    if (out_result != NULL) {
        *out_result = local;
    }
    return NOVA_EXT_OK;
}

int32_t NovaExtensionHost_InvokeEntryNegotiated(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                                const NovaExtensionHostProfile* host_profile,
                                                const NovaPluginContract* plugin_contract,
                                                NovaExtensionEntryFn entry,
                                                NovaNegotiationResult* out_result) {
    NovaNegotiationResult negotiated;
    NovaExtensionInitInfo adjusted;
    int32_t status;
    memset(&negotiated, 0, sizeof(negotiated));
    if (host == NULL || host->magic != NOVA_EXT_HOST_MAGIC) {
        if (out_result != NULL) {
            negotiated.status = NOVA_EXT_ERR_INVALID_ARGUMENT;
            copy_diag_buffer(negotiated.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, "invalid host");
            *out_result = negotiated;
        }
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (in_callback() || managed(host) != NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (info == NULL || entry == NULL) {
        set_diagnostic_text(host, "missing init info or entry function", NOVA_EXT_ERR_INVALID_ARGUMENT);
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        set_diagnostic_text(host, "init_info struct_size is shorter than required prefix",
                            NOVA_EXT_ERR_SHORT_STRUCT);
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    status = NovaExtension_NegotiateContract(host_profile, plugin_contract, &negotiated);
    if (status != NOVA_EXT_OK) {
        set_diagnostic_text(host, negotiated.diagnostic, status);
        if (out_result != NULL) {
            *out_result = negotiated;
        }
        return status;
    }
    if (negotiated.negotiated_abi.major != NOVA_EXT_ABI_MAJOR) {
        negotiated.status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        snprintf(negotiated.diagnostic, sizeof(negotiated.diagnostic),
                 "runtime host only supports ABI major %u (requested %u)",
                 (unsigned)NOVA_EXT_ABI_MAJOR, (unsigned)negotiated.negotiated_abi.major);
        set_diagnostic_text(host, negotiated.diagnostic, negotiated.status);
        if (out_result != NULL) {
            *out_result = negotiated;
        }
        return negotiated.status;
    }
    if (out_result != NULL) {
        *out_result = negotiated;
    }
    memset(&adjusted, 0, sizeof(adjusted));
    memcpy(&adjusted, info, info->struct_size < sizeof(adjusted) ? info->struct_size : sizeof(adjusted));
    if (adjusted.struct_size > sizeof(adjusted)) {
        adjusted.struct_size = (uint32_t)sizeof(adjusted);
    }
    adjusted.abi_major = negotiated.negotiated_abi.major;
    adjusted.abi_minor = negotiated.negotiated_abi.minor;
    if (adjusted.struct_size >= (uint32_t)sizeof(NovaExtensionInitInfo)) {
        adjusted.host_features = negotiated.negotiated_optional_features;
    }
    return invoke_entry_internal(host, &adjusted, entry, negotiated.negotiated_abi.minor);
}

/* ---- C21 Multi-plugin dependency ordering & lifecycle manager ---- */

static int validate_plugin_id(const char* id, uint32_t len, int32_t* out_error) {
    if (id == NULL || len == 0u || len > NOVA_EXT_MAX_PLUGIN_ID) {
        if (out_error != NULL) {
            *out_error = NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        return 0;
    }
    if (memchr(id, '\0', len) != NULL) {
        if (out_error != NULL) {
            *out_error = NOVA_EXT_ERR_INVALID_ENCODING;
        }
        return 0;
    }
    return 1;
}

static uint32_t find_descriptor_index(const NovaPluginDescriptor* descriptors, uint32_t count,
                                      const char* id, uint32_t len) {
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        if (descriptors[i].plugin_id_len == len &&
            memcmp(descriptors[i].plugin_id, id, len) == 0) {
            return i;
        }
    }
    return count;
}

int32_t NovaPluginGraph_ResolveLoadOrder(const NovaPluginDescriptor* descriptors, uint32_t count,
                                         uint32_t* out_order, char* out_diagnostic,
                                         uint32_t diagnostic_capacity) {
    uint8_t adj[NOVA_EXT_MAX_PLUGINS][NOVA_EXT_MAX_PLUGINS];
    uint32_t in_degree[NOVA_EXT_MAX_PLUGINS];
    uint8_t done[NOVA_EXT_MAX_PLUGINS];
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    uint32_t i;
    uint32_t j;
    uint32_t emitted = 0u;

    diag[0] = '\0';
    if (out_diagnostic != NULL && diagnostic_capacity > 0u) {
        out_diagnostic[0] = '\0';
    }
    if (descriptors == NULL || out_order == NULL || count == 0u) {
        copy_diag_buffer(out_diagnostic, diagnostic_capacity, "invalid plugin graph arguments");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (count > NOVA_EXT_MAX_PLUGINS) {
        copy_diag_buffer(out_diagnostic, diagnostic_capacity, "plugin count exceeds graph capacity");
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    memset(adj, 0, sizeof(adj));
    memset(in_degree, 0, sizeof(in_degree));
    memset(done, 0, sizeof(done));

    /* Validate descriptors and check duplicate plugin IDs. */
    for (i = 0u; i < count; ++i) {
        int32_t id_err = NOVA_EXT_OK;
        if (descriptors[i].struct_size < NOVA_PLUGIN_DESCRIPTOR_REQUIRED_SIZE) {
            copy_diag_buffer(out_diagnostic, diagnostic_capacity,
                             "plugin descriptor struct_size is shorter than required prefix");
            return NOVA_EXT_ERR_SHORT_STRUCT;
        }
        if (!validate_plugin_id(descriptors[i].plugin_id, descriptors[i].plugin_id_len, &id_err)) {
            copy_diag_buffer(out_diagnostic, diagnostic_capacity, "invalid plugin_id in descriptor");
            return id_err;
        }
        if (descriptors[i].dependency_count > NOVA_EXT_MAX_DEPENDENCIES) {
            copy_diag_buffer(out_diagnostic, diagnostic_capacity, "plugin dependency count exceeds limit");
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
        if (descriptors[i].dependency_count > 0u && descriptors[i].dependencies == NULL) {
            copy_diag_buffer(out_diagnostic, diagnostic_capacity, "missing dependencies array");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        for (j = 0u; j < i; ++j) {
            if (descriptors[j].plugin_id_len == descriptors[i].plugin_id_len &&
                memcmp(descriptors[j].plugin_id, descriptors[i].plugin_id,
                       descriptors[i].plugin_id_len) == 0) {
                snprintf(diag, sizeof(diag), "duplicate plugin_id: '%.*s'",
                         (int)descriptors[i].plugin_id_len, descriptors[i].plugin_id);
                copy_diag_buffer(out_diagnostic, diagnostic_capacity, diag);
                return NOVA_EXT_ERR_ALREADY_EXISTS;
            }
        }
    }

    /* Build provider -> dependent adjacency matrix. */
    for (i = 0u; i < count; ++i) {
        uint32_t d;
        for (d = 0u; d < descriptors[i].dependency_count; ++d) {
            const NovaPluginDependency* dep = &descriptors[i].dependencies[d];
            int32_t dep_err = NOVA_EXT_OK;
            uint32_t provider;
            if (!validate_plugin_id(dep->plugin_id, dep->plugin_id_len, &dep_err)) {
                copy_diag_buffer(out_diagnostic, diagnostic_capacity, "invalid dependency plugin_id");
                return dep_err;
            }
            provider = find_descriptor_index(descriptors, count, dep->plugin_id, dep->plugin_id_len);
            if (provider == count) {
                snprintf(diag, sizeof(diag), "plugin '%.*s' missing required dependency '%.*s'",
                         (int)descriptors[i].plugin_id_len, descriptors[i].plugin_id,
                         (int)dep->plugin_id_len, dep->plugin_id);
                copy_diag_buffer(out_diagnostic, diagnostic_capacity, diag);
                return NOVA_EXT_ERR_DEPENDENCY_MISSING;
            }
            if (provider == i) {
                snprintf(diag, sizeof(diag), "dependency cycle: plugin '%.*s' depends on itself",
                         (int)descriptors[i].plugin_id_len, descriptors[i].plugin_id);
                copy_diag_buffer(out_diagnostic, diagnostic_capacity, diag);
                return NOVA_EXT_ERR_DEPENDENCY_CYCLE;
            }
            if ((dep->min_version.major != 0u || dep->min_version.minor != 0u) &&
                compare_abi_version(descriptors[provider].plugin_version, dep->min_version) < 0) {
                snprintf(diag, sizeof(diag),
                         "plugin '%.*s' requires dependency '%.*s' >= %u.%u (found %u.%u)",
                         (int)descriptors[i].plugin_id_len, descriptors[i].plugin_id,
                         (int)dep->plugin_id_len, dep->plugin_id,
                         (unsigned)dep->min_version.major, (unsigned)dep->min_version.minor,
                         (unsigned)descriptors[provider].plugin_version.major,
                         (unsigned)descriptors[provider].plugin_version.minor);
                copy_diag_buffer(out_diagnostic, diagnostic_capacity, diag);
                return NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED;
            }
            if (adj[provider][i] == 0u) {
                adj[provider][i] = 1u;
                in_degree[i] += 1u;
            }
        }
    }

    /* Deterministic Kahn's topological sort (smallest descriptor index breaks ties). */
    while (emitted < count) {
        uint32_t picked = count;
        for (i = 0u; i < count; ++i) {
            if (done[i] == 0u && in_degree[i] == 0u) {
                picked = i;
                break;
            }
        }
        if (picked == count) {
            for (i = 0u; i < count; ++i) {
                if (done[i] == 0u) {
                    snprintf(diag, sizeof(diag), "dependency cycle detected involving plugin '%.*s'",
                             (int)descriptors[i].plugin_id_len, descriptors[i].plugin_id);
                    break;
                }
            }
            copy_diag_buffer(out_diagnostic, diagnostic_capacity, diag);
            return NOVA_EXT_ERR_DEPENDENCY_CYCLE;
        }
        done[picked] = 1u;
        out_order[emitted++] = picked;
        for (j = 0u; j < count; ++j) {
            if (adj[picked][j] != 0u) {
                in_degree[j] -= 1u;
            }
        }
    }
    return NOVA_EXT_OK;
}

int32_t NovaPluginGraph_ResolveUnloadOrder(const NovaPluginDescriptor* descriptors, uint32_t count,
                                           uint32_t* out_order, char* out_diagnostic,
                                           uint32_t diagnostic_capacity) {
    uint32_t load_order[NOVA_EXT_MAX_PLUGINS];
    int32_t status;
    uint32_t i;
    status = NovaPluginGraph_ResolveLoadOrder(descriptors, count, load_order, out_diagnostic,
                                              diagnostic_capacity);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    for (i = 0u; i < count; ++i) {
        out_order[i] = load_order[count - 1u - i];
    }
    return NOVA_EXT_OK;
}

int32_t NovaPluginManager_Init(NovaPluginManager* manager, const NovaExtensionHostProfile* host_profile,
                               const NovaExtensionIdentity* host_identity) {
    if (manager == NULL || host_profile == NULL || host_identity == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (host_profile->struct_size < NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    memset(manager, 0, sizeof(*manager));
    manager->host_profile = *host_profile;
    manager->host_identity = *host_identity;
    return NOVA_EXT_OK;
}

int32_t NovaPluginManager_LoadAll(NovaPluginManager* manager, NovaPluginDescriptor* descriptors,
                                  uint32_t count, uint32_t* out_load_order, uint32_t* out_loaded_count) {
    uint32_t order[NOVA_EXT_MAX_PLUGINS];
    NovaNegotiationResult negotiations[NOVA_EXT_MAX_PLUGINS];
    int32_t status;
    uint32_t i;
    uint32_t step;

    if (out_loaded_count != NULL) {
        *out_loaded_count = 0u;
    }
    if (manager == NULL || descriptors == NULL || count == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (count > NOVA_EXT_MAX_PLUGINS) {
        copy_diag_buffer(manager->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "plugin count exceeds manager capacity");
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    if (in_callback() || manager->loaded_count != 0u || manager->plugin_count != 0u) {
        copy_diag_buffer(manager->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "plugin manager is already populated or inside callback");
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    manager->diagnostic[0] = '\0';

    /* Phase 1: resolve dependency graph (detect missing deps, cycles, bad IDs). */
    status = NovaPluginGraph_ResolveLoadOrder(descriptors, count, order, manager->diagnostic,
                                              NOVA_EXT_DIAGNOSTIC_CAPACITY);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    /* Phase 2: negotiate every plugin contract & identity before loading any plugin. */
    for (i = 0u; i < count; ++i) {
        const char* id_error;
        uint32_t idx = order[i];
        status = NovaExtension_NegotiateContract(&manager->host_profile, &descriptors[idx].contract,
                                                 &negotiations[idx]);
        if (status != NOVA_EXT_OK) {
            snprintf(manager->diagnostic, sizeof(manager->diagnostic), "plugin '%.*s': %s",
                     (int)descriptors[idx].plugin_id_len, descriptors[idx].plugin_id,
                     negotiations[idx].diagnostic);
            return status;
        }
        if (negotiations[idx].negotiated_abi.major != NOVA_EXT_ABI_MAJOR) {
            snprintf(manager->diagnostic, sizeof(manager->diagnostic),
                     "plugin '%.*s': runtime only supports ABI major %u",
                     (int)descriptors[idx].plugin_id_len, descriptors[idx].plugin_id,
                     (unsigned)NOVA_EXT_ABI_MAJOR);
            return NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        }
        id_error = identity_error(&manager->host_identity, &descriptors[idx].image.identity);
        if (id_error != NULL) {
            snprintf(manager->diagnostic, sizeof(manager->diagnostic), "plugin '%.*s': incompatible %s",
                     (int)descriptors[idx].plugin_id_len, descriptors[idx].plugin_id, id_error);
            return NOVA_EXT_ERR_ABI_MISMATCH;
        }
    }

    /* Phase 3: record plugin metadata and deduplicated dependency indices. */
    memset(manager->plugins, 0, sizeof(manager->plugins));
    for (i = 0u; i < count; ++i) {
        NovaManagedPlugin* dst = &manager->plugins[i];
        uint32_t d;
        dst->in_use = 1u;
        dst->loaded = 0u;
        dst->plugin_id_len = descriptors[i].plugin_id_len;
        memcpy(dst->plugin_id, descriptors[i].plugin_id, descriptors[i].plugin_id_len);
        dst->plugin_id[descriptors[i].plugin_id_len] = '\0';
        dst->plugin_version = descriptors[i].plugin_version;
        dst->negotiated_abi = negotiations[i].negotiated_abi;
        dst->negotiated_optional_features = negotiations[i].negotiated_optional_features;
        dst->dependency_count = 0u;
        for (d = 0u; d < descriptors[i].dependency_count; ++d) {
            const NovaPluginDependency* dep = &descriptors[i].dependencies[d];
            uint32_t provider = find_descriptor_index(descriptors, count, dep->plugin_id,
                                                      dep->plugin_id_len);
            uint32_t k;
            int duplicate = 0;
            for (k = 0u; k < dst->dependency_count; ++k) {
                if (dst->dependency_indices[k] == provider) {
                    duplicate = 1;
                    break;
                }
            }
            if (!duplicate) {
                dst->dependency_indices[dst->dependency_count++] = provider;
            }
        }
    }

    /* Phase 4: load in topological order; roll back reverse-topologically on failure. */
    for (step = 0u; step < count; ++step) {
        uint32_t idx = order[step];
        NovaManagedPlugin* plugin = &manager->plugins[idx];
        status = prepare_generation_internal(&plugin->slot, &manager->host_identity,
                                             &descriptors[idx].image, descriptors[idx].initial_states,
                                             descriptors[idx].initial_state_count, 0u,
                                             plugin->negotiated_abi.minor,
                                             plugin->negotiated_optional_features);
        if (status == NOVA_EXT_OK) {
            status = NovaExtension_Stop(&plugin->slot);
        }
        if (status == NOVA_EXT_OK) {
            status = NovaExtension_Publish(&plugin->slot, 0u);
        }
        if (status != NOVA_EXT_OK) {
            uint32_t r;
            snprintf(manager->diagnostic, sizeof(manager->diagnostic),
                     "failed loading plugin '%s' (status %d): %s", plugin->plugin_id, (int)status,
                     plugin->slot.diagnostic);
            if (plugin->slot.candidate != NULL) {
                (void)NovaExtension_Abort(&plugin->slot);
            }
            for (r = step; r-- > 0u;) {
                uint32_t rollback_idx = order[r];
                (void)NovaExtension_Unload(&manager->plugins[rollback_idx].slot);
                manager->plugins[rollback_idx].loaded = 0u;
            }
            memset(manager->plugins, 0, sizeof(manager->plugins));
            manager->plugin_count = 0u;
            manager->loaded_count = 0u;
            return status;
        }
        plugin->loaded = 1u;
        plugin->load_sequence = ++manager->next_load_sequence;
        manager->load_order[step] = idx;
        manager->loaded_count += 1u;
        if (out_load_order != NULL) {
            out_load_order[step] = idx;
        }
    }

    manager->plugin_count = count;
    if (out_loaded_count != NULL) {
        *out_loaded_count = count;
    }
    return NOVA_EXT_OK;
}

int32_t NovaPluginManager_UnloadAll(NovaPluginManager* manager, uint32_t* out_unload_order,
                                    uint32_t* out_unloaded_count) {
    uint32_t i;
    uint32_t unloaded = 0u;
    if (out_unloaded_count != NULL) {
        *out_unloaded_count = 0u;
    }
    if (manager == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (in_callback()) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    manager->diagnostic[0] = '\0';
    for (i = manager->plugin_count; i-- > 0u;) {
        uint32_t idx = manager->load_order[i];
        NovaManagedPlugin* plugin = &manager->plugins[idx];
        int32_t status;
        if (!plugin->in_use || !plugin->loaded) {
            continue;
        }
        status = NovaExtension_Unload(&plugin->slot);
        if (status != NOVA_EXT_OK) {
            snprintf(manager->diagnostic, sizeof(manager->diagnostic),
                     "failed unloading plugin '%s' (status %d)", plugin->plugin_id, (int)status);
            if (out_unloaded_count != NULL) {
                *out_unloaded_count = unloaded;
            }
            return status;
        }
        plugin->loaded = 0u;
        manager->loaded_count -= 1u;
        if (out_unload_order != NULL) {
            out_unload_order[unloaded] = idx;
        }
        unloaded += 1u;
    }
    if (manager->loaded_count == 0u) {
        memset(manager->plugins, 0, sizeof(manager->plugins));
        manager->plugin_count = 0u;
    }
    if (out_unloaded_count != NULL) {
        *out_unloaded_count = unloaded;
    }
    return NOVA_EXT_OK;
}

int32_t NovaPluginManager_UnloadOne(NovaPluginManager* manager, const char* plugin_id,
                                    uint32_t plugin_id_len) {
    uint32_t target = NOVA_EXT_MAX_PLUGINS;
    uint32_t i;
    uint32_t d;
    int32_t status;
    if (manager == NULL || plugin_id == NULL || plugin_id_len == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (in_callback()) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    for (i = 0u; i < manager->plugin_count; ++i) {
        if (manager->plugins[i].in_use && manager->plugins[i].loaded &&
            manager->plugins[i].plugin_id_len == plugin_id_len &&
            memcmp(manager->plugins[i].plugin_id, plugin_id, plugin_id_len) == 0) {
            target = i;
            break;
        }
    }
    if (target == NOVA_EXT_MAX_PLUGINS) {
        copy_diag_buffer(manager->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, "plugin not loaded");
        return NOVA_EXT_ERR_NOT_FOUND;
    }
    for (i = 0u; i < manager->plugin_count; ++i) {
        if (i == target || !manager->plugins[i].in_use || !manager->plugins[i].loaded) {
            continue;
        }
        for (d = 0u; d < manager->plugins[i].dependency_count; ++d) {
            if (manager->plugins[i].dependency_indices[d] == target) {
                snprintf(manager->diagnostic, sizeof(manager->diagnostic),
                         "cannot unload '%s': still required by active plugin '%s'",
                         manager->plugins[target].plugin_id, manager->plugins[i].plugin_id);
                return NOVA_EXT_ERR_DEPENDENCY_IN_USE;
            }
        }
    }
    status = NovaExtension_Unload(&manager->plugins[target].slot);
    if (status != NOVA_EXT_OK) {
        snprintf(manager->diagnostic, sizeof(manager->diagnostic),
                 "failed unloading plugin '%s' (status %d)", manager->plugins[target].plugin_id,
                 (int)status);
        return status;
    }
    manager->plugins[target].loaded = 0u;
    manager->loaded_count -= 1u;
    if (manager->loaded_count == 0u) {
        memset(manager->plugins, 0, sizeof(manager->plugins));
        manager->plugin_count = 0u;
    }
    manager->diagnostic[0] = '\0';
    return NOVA_EXT_OK;
}

NovaExtensionSlot* NovaPluginManager_FindSlot(NovaPluginManager* manager, const char* plugin_id,
                                              uint32_t plugin_id_len) {
    uint32_t i;
    if (manager == NULL || plugin_id == NULL || plugin_id_len == 0u) {
        return NULL;
    }
    for (i = 0u; i < manager->plugin_count; ++i) {
        if (manager->plugins[i].in_use && manager->plugins[i].loaded &&
            manager->plugins[i].plugin_id_len == plugin_id_len &&
            memcmp(manager->plugins[i].plugin_id, plugin_id, plugin_id_len) == 0) {
            return &manager->plugins[i].slot;
        }
    }
    return NULL;
}

const char* NovaPluginManager_Diagnostic(const NovaPluginManager* manager) {
    if (manager == NULL) {
        return "";
    }
    return manager->diagnostic;
}

/* ---- C21 Transactional live plugin upgrade & state migration ---- */

struct NovaUpgradeSnapshotRecord {
    char language[NOVA_EXT_MAX_LANGUAGE_NAME + 1u];
    uint32_t language_len;
    uint8_t* bytes;
    uint32_t size;
};

static void free_upgrade_snapshots(NovaUpgradeTransaction* tx) {
    uint32_t i;
    if (tx == NULL || tx->snapshots == NULL) {
        return;
    }
    for (i = 0u; i < tx->exported_count; ++i) {
        free(tx->snapshots[i].bytes);
        tx->snapshots[i].bytes = NULL;
        tx->snapshots[i].size = 0u;
    }
    free(tx->snapshots);
    tx->snapshots = NULL;
}

static int32_t invoke_export_callback(NovaUpgradeTransaction* tx, NovaExtensionGeneration* v1,
                                      const ExtensionInstance* item, uint8_t* out_bytes,
                                      uint32_t out_capacity, uint32_t* out_written) {
    int32_t status;
    NovaExtensionHost_ClearDiagnostic(&v1->host);
    callback_generation = v1;
    if (tx->export_state != NULL) {
        status = tx->export_state(item->table, item->object, item->table->language_name,
                                  item->table->language_name_len, out_bytes, out_capacity,
                                  out_written, tx->migration_user_data);
    } else {
        status = item->table->snapshot(item->object, item->table->user_data, out_bytes, out_capacity,
                                       out_written);
    }
    callback_generation = NULL;
    if (v1->host.last_status != NOVA_EXT_OK) {
        return v1->host.last_status;
    }
    return status;
}

int32_t NovaExtension_PrepareUpgrade(NovaUpgradeTransaction* tx, NovaExtensionSlot* slot,
                                     const NovaUpgradeRequest* request) {
    NovaExtensionGeneration* g;
    const char* id_error;
    int32_t status;
    if (tx == NULL || slot == NULL || request == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(tx, 0, sizeof(*tx));
    tx->slot = slot;
    if (request->struct_size < NOVA_UPGRADE_REQUEST_REQUIRED_SIZE) {
        tx->last_status = NOVA_EXT_ERR_SHORT_STRUCT;
        tx->cause_status = NOVA_EXT_ERR_SHORT_STRUCT;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "upgrade request struct_size is shorter than required prefix");
        return tx->last_status;
    }
    if (request->host_profile == NULL || request->host_identity == NULL ||
        request->candidate_contract == NULL || request->candidate_image == NULL ||
        request->candidate_image->entry == NULL || request->candidate_image->library == NULL) {
        tx->last_status = NOVA_EXT_ERR_INVALID_ARGUMENT;
        tx->cause_status = NOVA_EXT_ERR_INVALID_ARGUMENT;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "upgrade request is missing required profile, contract, or candidate image");
        return tx->last_status;
    }
    if (in_callback() || slot->active == NULL || slot->candidate != NULL || slot->retired != NULL ||
        slot->stopped != 0u || slot->revision == UINT64_MAX) {
        tx->last_status = NOVA_EXT_ERR_INVALID_STATE;
        tx->cause_status = NOVA_EXT_ERR_INVALID_STATE;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "slot is not in an idle active state for upgrade");
        return tx->last_status;
    }
    for (g = generations; g != NULL; g = g->next) {
        if (g->image.library == request->candidate_image->library ||
            g->image.entry == request->candidate_image->entry) {
            tx->last_status = NOVA_EXT_ERR_INVALID_STATE;
            tx->cause_status = NOVA_EXT_ERR_INVALID_STATE;
            tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                             "candidate v2 aliases an active plugin image or entry point");
            return tx->last_status;
        }
    }

    /* Negotiate v2 contract against host profile BEFORE stopping v1. */
    status = NovaExtension_NegotiateContract(request->host_profile, request->candidate_contract,
                                             &tx->negotiation);
    if (status != NOVA_EXT_OK) {
        tx->last_status = status;
        tx->cause_status = status;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->negotiation.diagnostic);
        copy_diag_buffer(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->negotiation.diagnostic);
        return status;
    }
    if (tx->negotiation.negotiated_abi.major != NOVA_EXT_ABI_MAJOR) {
        tx->last_status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        tx->cause_status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        snprintf(tx->diagnostic, sizeof(tx->diagnostic),
                 "runtime host only supports ABI major %u", (unsigned)NOVA_EXT_ABI_MAJOR);
        copy_diag_buffer(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        return tx->last_status;
    }
    id_error = identity_error(request->host_identity, &request->candidate_image->identity);
    if (id_error != NULL) {
        tx->last_status = NOVA_EXT_ERR_ABI_MISMATCH;
        tx->cause_status = NOVA_EXT_ERR_ABI_MISMATCH;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        snprintf(tx->diagnostic, sizeof(tx->diagnostic), "incompatible %s", id_error);
        copy_diag_buffer(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        return tx->last_status;
    }

    /* Freeze admission and verify v1 has zero active leases before snapshotting. */
    status = NovaExtension_Stop(slot);
    if (status != NOVA_EXT_OK) {
        tx->last_status = status;
        tx->cause_status = status;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "failed to stop slot admission for upgrade");
        return status;
    }
    status = NovaExtension_Drain(slot);
    if (status != NOVA_EXT_OK) {
        slot->stopped = 0u;
        tx->last_status = status;
        tx->cause_status = status;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "active leases prevent upgrade drain; v1 resumed");
        copy_diag_buffer(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        return status;
    }

    tx->host_profile = *request->host_profile;
    tx->host_identity = *request->host_identity;
    tx->candidate_contract = *request->candidate_contract;
    tx->candidate_image = request->candidate_image;
    tx->export_state = request->export_state;
    tx->import_state = request->import_state;
    tx->migration_user_data = request->migration_user_data;
    tx->baseline = request->baseline;
    tx->phase = NOVA_UPGRADE_PHASE_PREPARED;
    tx->last_status = NOVA_EXT_OK;
    tx->cause_status = NOVA_EXT_OK;
    tx->cleanup_status = NOVA_EXT_OK;
    slot->diagnostic[0] = '\0';
    return NOVA_EXT_OK;
}

int32_t NovaExtension_ExportUpgradeState(NovaUpgradeTransaction* tx) {
    NovaExtensionGeneration* v1;
    uint32_t count;
    uint32_t i;
    int32_t cause = NOVA_EXT_OK;

    if (tx == NULL || in_callback() || tx->phase != NOVA_UPGRADE_PHASE_PREPARED ||
        tx->slot == NULL || tx->slot->active == NULL || tx->slot->stopped == 0u ||
        NovaExtension_Drain(tx->slot) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    v1 = tx->slot->active;
    count = v1->count;
    tx->exported_count = 0u;
    if (count == 0u) {
        tx->phase = NOVA_UPGRADE_PHASE_EXPORTED;
        tx->last_status = NOVA_EXT_OK;
        return NOVA_EXT_OK;
    }
    if (sizeof(NovaUpgradeSnapshotRecord) > SIZE_MAX / (size_t)count) {
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
        tx->last_status = NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "snapshot table allocation size overflow");
        return tx->last_status;
    }
    tx->snapshots = (NovaUpgradeSnapshotRecord*)calloc((size_t)count, sizeof(NovaUpgradeSnapshotRecord));
    if (tx->snapshots == NULL) {
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
        tx->last_status = NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED;
        copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                         "out of memory allocating upgrade snapshot table");
        return tx->last_status;
    }

    for (i = 0u; i < count; ++i) {
        const ExtensionInstance* item = &v1->instances[i];
        NovaUpgradeSnapshotRecord* rec = &tx->snapshots[i];
        uint32_t needed = 0u;
        uint32_t written = 0u;
        int32_t st;
        if (item->table == NULL || item->table->language_name == NULL ||
            item->table->language_name_len == 0u ||
            item->table->language_name_len > NOVA_EXT_MAX_LANGUAGE_NAME) {
            cause = NOVA_EXT_ERR_INVALID_STATE;
            break;
        }
        memcpy(rec->language, item->table->language_name, item->table->language_name_len);
        rec->language[item->table->language_name_len] = '\0';
        rec->language_len = item->table->language_name_len;

        st = invoke_export_callback(tx, v1, item, NULL, 0u, &needed);
        if (st != NOVA_EXT_OK && st != NOVA_EXT_ERR_BUFFER_TOO_SMALL) {
            cause = st;
            break;
        }
        if (needed > NOVA_EXT_MAX_ALLOC_BYTES) {
            cause = NOVA_EXT_ERR_OUT_OF_MEMORY;
            break;
        }
        if (needed > 0u) {
            rec->bytes = (uint8_t*)malloc((size_t)needed);
            if (rec->bytes == NULL) {
                cause = NOVA_EXT_ERR_OUT_OF_MEMORY;
                break;
            }
            st = invoke_export_callback(tx, v1, item, rec->bytes, needed, &written);
            if (st != NOVA_EXT_OK || written > needed) {
                free(rec->bytes);
                rec->bytes = NULL;
                cause = st != NOVA_EXT_OK ? st : NOVA_EXT_ERR_INVALID_STATE;
                break;
            }
            rec->size = written;
        }
        tx->exported_count += 1u;
    }

    if (cause != NOVA_EXT_OK) {
        snprintf(tx->diagnostic, sizeof(tx->diagnostic),
                 "upgrade state export failed on instance %u (cause %d); v1 resumed",
                 (unsigned)tx->exported_count, (int)cause);
        copy_diag_buffer(tx->slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        free_upgrade_snapshots(tx);
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = cause;
        tx->last_status = NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED;
        return tx->last_status;
    }

    tx->phase = NOVA_UPGRADE_PHASE_EXPORTED;
    tx->last_status = NOVA_EXT_OK;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_StageUpgradeCandidate(NovaUpgradeTransaction* tx) {
    NovaExtensionGeneration* g;
    NovaExtensionInitInfo info;
    int32_t status = NOVA_EXT_OK;
    int import_failed = 0;
    uint32_t count;
    uint32_t i;

    if (tx == NULL || in_callback() || tx->phase != NOVA_UPGRADE_PHASE_EXPORTED ||
        tx->slot == NULL || tx->slot->active == NULL || tx->slot->candidate != NULL ||
        tx->slot->retired != NULL || tx->slot->stopped == 0u || tx->candidate_image == NULL ||
        tx->candidate_image->entry == NULL || tx->candidate_image->library == NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    for (g = generations; g != NULL; g = g->next) {
        if (g->image.library == tx->candidate_image->library ||
            g->image.entry == tx->candidate_image->entry) {
            free_upgrade_snapshots(tx);
            tx->slot->stopped = 0u;
            tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            tx->cause_status = NOVA_EXT_ERR_INVALID_STATE;
            tx->last_status = NOVA_EXT_ERR_INVALID_STATE;
            copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                             "candidate v2 aliases an existing generation");
            return tx->last_status;
        }
    }

    count = tx->exported_count;
    if (count > NOVA_EXT_MAX_INSTANCES ||
        (count != 0u && sizeof(ExtensionInstance) > SIZE_MAX / (size_t)count)) {
        free_upgrade_snapshots(tx);
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = NOVA_EXT_ERR_OUT_OF_CAPACITY;
        tx->last_status = NOVA_EXT_ERR_OUT_OF_CAPACITY;
        return tx->last_status;
    }

    g = (NovaExtensionGeneration*)calloc(1u, sizeof(*g));
    if (g == NULL) {
        free_upgrade_snapshots(tx);
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
        tx->last_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
        return tx->last_status;
    }
    if (count != 0u) {
        g->instances = (ExtensionInstance*)calloc((size_t)count, sizeof(ExtensionInstance));
        if (g->instances == NULL) {
            free(g);
            free_upgrade_snapshots(tx);
            tx->slot->stopped = 0u;
            tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            tx->cause_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
            tx->last_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
            return tx->last_status;
        }
    }

    NovaExtensionHost_Init(&g->host);
    g->previous = tx->slot->active;
    g->revision = tx->slot->revision;
    g->image = *tx->candidate_image;
    if (NovaExtensionHost_IssueToken(&g->host, &g->token) == NULL) {
        free(g->instances);
        free(g);
        free_upgrade_snapshots(tx);
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = NOVA_EXT_ERR_INVALID_STATE;
        tx->last_status = NOVA_EXT_ERR_INVALID_STATE;
        return tx->last_status;
    }
    /* Candidate handle is now owned by generation g and guaranteed to be released on rollback/unload. */
    tx->candidate_image->library = NULL;

    NovaExtensionHost_FillInitInfo(&g->host, &g->token, &info);
    info.abi_major = tx->negotiation.negotiated_abi.major;
    info.abi_minor = tx->negotiation.negotiated_abi.minor;
    info.host_features = tx->negotiation.negotiated_optional_features;
    status = invoke_entry_internal(&g->host, &info, g->image.entry, tx->negotiation.negotiated_abi.minor);
    g->next = generations;
    generations = g;

    if (status == NOVA_EXT_OK && g->host.registered_count == 0u) {
        status = NOVA_EXT_ERR_MISSING_SYMBOL;
    }

    tx->imported_count = 0u;
    if (status == NOVA_EXT_OK) {
        for (i = 0u; i < count; ++i) {
            const NovaUpgradeSnapshotRecord* snap = &tx->snapshots[i];
            ExtensionInstance* item = &g->instances[i];
            const NovaLanguageTableV1* v2_table = find_language(&g->host, snap->language,
                                                                snap->language_len);
            if (v2_table == NULL) {
                status = NOVA_EXT_ERR_NOT_FOUND;
                import_failed = 1;
                break;
            }
            NovaExtensionHost_ClearDiagnostic(&g->host);
            callback_generation = g;
            item->table = v2_table;
            item->object = v2_table->create(v2_table->user_data);
            if (item->object == NULL) {
                status = NOVA_EXT_ERR_OUT_OF_MEMORY;
            } else {
                g->count++;
                if (g->host.last_status == NOVA_EXT_OK) {
                    if (tx->import_state != NULL) {
                        status = tx->import_state(v2_table, item->object, snap->language,
                                                  snap->language_len, snap->bytes, snap->size,
                                                  tx->migration_user_data);
                    } else if (snap->bytes != NULL) {
                        status = v2_table->restore(item->object, v2_table->user_data, snap->bytes,
                                                   snap->size);
                    }
                }
            }
            callback_generation = NULL;
            if (g->host.last_status != NOVA_EXT_OK) {
                status = g->host.last_status;
            }
            if (status != NOVA_EXT_OK) {
                import_failed = 1;
                break;
            }
            tx->imported_count += 1u;
        }
    }

    if (status != NOVA_EXT_OK) {
        const char* detail = NovaExtensionHost_Diagnostic(&g->host);
        if (import_failed) {
            snprintf(tx->diagnostic, sizeof(tx->diagnostic),
                     "v2 import_state failed on instance %u (cause %d): %s; rolled back to v1",
                     (unsigned)tx->imported_count, (int)status, detail);
        } else {
            snprintf(tx->diagnostic, sizeof(tx->diagnostic),
                     "v2 candidate load failed (status %d): %s; rolled back to v1",
                     (int)status, detail);
        }
        copy_diag_buffer(tx->slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        free_upgrade_snapshots(tx);
        g->retired = 1;
        tx->slot->retired = g;
        tx->cleanup_status = NovaExtension_Cleanup(tx->slot);
        tx->slot->stopped = 0u;
        tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        tx->cause_status = status;
        tx->last_status = import_failed ? NOVA_EXT_ERR_UPGRADE_IMPORT_FAILED : status;
        return tx->last_status;
    }

    tx->slot->baseline = tx->baseline;
    tx->slot->candidate = g;
    tx->phase = NOVA_UPGRADE_PHASE_STAGED;
    tx->last_status = NOVA_EXT_OK;
    return NOVA_EXT_OK;
}

int32_t NovaExtension_CommitUpgrade(NovaUpgradeTransaction* tx) {
    int32_t status;
    if (tx == NULL || in_callback() || tx->phase != NOVA_UPGRADE_PHASE_STAGED || tx->slot == NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    status = NovaExtension_Publish(tx->slot, tx->baseline);
    if (status != NOVA_EXT_OK) {
        tx->last_status = status;
        tx->cause_status = status;
        snprintf(tx->diagnostic, sizeof(tx->diagnostic),
                 "upgrade commit publish rejected (status %d)", (int)status);
        copy_diag_buffer(tx->slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        return status;
    }
    free_upgrade_snapshots(tx);
    tx->cleanup_status = NovaExtension_Cleanup(tx->slot);
    tx->phase = NOVA_UPGRADE_PHASE_COMMITTED;
    tx->last_status = NOVA_EXT_OK;
    tx->cause_status = NOVA_EXT_OK;
    tx->diagnostic[0] = '\0';
    return NOVA_EXT_OK;
}

int32_t NovaExtension_RollbackUpgrade(NovaUpgradeTransaction* tx) {
    if (tx == NULL || in_callback() || tx->slot == NULL) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (tx->phase != NOVA_UPGRADE_PHASE_PREPARED && tx->phase != NOVA_UPGRADE_PHASE_EXPORTED &&
        tx->phase != NOVA_UPGRADE_PHASE_STAGED) {
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    free_upgrade_snapshots(tx);
    if (tx->phase == NOVA_UPGRADE_PHASE_STAGED && tx->slot->candidate != NULL) {
        tx->cleanup_status = NovaExtension_Abort(tx->slot);
    } else {
        tx->slot->stopped = 0u;
        tx->cleanup_status = NOVA_EXT_OK;
    }
    tx->phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
    if (tx->cleanup_status != NOVA_EXT_OK) {
        tx->last_status = NOVA_EXT_ERR_UPGRADE_ROLLBACK_FAILED;
        tx->cause_status = tx->cleanup_status;
        snprintf(tx->diagnostic, sizeof(tx->diagnostic),
                 "upgrade rolled back to v1; v2 cleanup pending retry (status %d)",
                 (int)tx->cleanup_status);
        copy_diag_buffer(tx->slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx->diagnostic);
        return tx->last_status;
    }
    tx->last_status = NOVA_EXT_OK;
    tx->cause_status = NOVA_EXT_OK;
    copy_diag_buffer(tx->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, "upgrade rolled back cleanly to v1");
    return NOVA_EXT_OK;
}

int32_t NovaExtension_ExecuteUpgrade(NovaExtensionSlot* slot, const NovaUpgradeRequest* request,
                                     NovaUpgradeResult* out_result) {
    NovaUpgradeTransaction tx;
    int32_t status;
    memset(&tx, 0, sizeof(tx));
    if (out_result != NULL) {
        memset(out_result, 0, sizeof(*out_result));
    }
    status = NovaExtension_PrepareUpgrade(&tx, slot, request);
    if (status == NOVA_EXT_OK) {
        status = NovaExtension_ExportUpgradeState(&tx);
    }
    if (status == NOVA_EXT_OK) {
        status = NovaExtension_StageUpgradeCandidate(&tx);
    }
    if (status == NOVA_EXT_OK) {
        status = NovaExtension_CommitUpgrade(&tx);
        if (status != NOVA_EXT_OK && tx.phase == NOVA_UPGRADE_PHASE_STAGED) {
            (void)NovaExtension_RollbackUpgrade(&tx);
        }
    }
    if (out_result != NULL) {
        out_result->status = status;
        out_result->cause_status = tx.cause_status;
        out_result->cleanup_status = tx.cleanup_status;
        out_result->final_phase = tx.phase;
        out_result->exported_count = tx.exported_count;
        out_result->imported_count = tx.imported_count;
        out_result->rolled_back = tx.phase == NOVA_UPGRADE_PHASE_ROLLED_BACK ? 1u : 0u;
        out_result->negotiation = tx.negotiation;
        copy_diag_buffer(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, tx.diagnostic);
    }
    return status;
}
