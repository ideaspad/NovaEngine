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
    if (table->abi_minor > NOVA_EXT_ABI_MINOR) {
        set_diagnostic_text(host, "host ABI minor is lower than language table requires",
                            NOVA_EXT_ERR_ABI_MISMATCH);
        return NOVA_EXT_ERR_ABI_MISMATCH;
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

int32_t NovaExtensionHost_InvokeEntry(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                      NovaExtensionEntryFn entry) {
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
    if (info->abi_minor > NOVA_EXT_ABI_MINOR) {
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

int32_t NovaExtension_Prepare(NovaExtensionSlot* slot, const NovaExtensionIdentity* host,
                              NovaExtensionImage* image, const NovaExtensionState* states,
                              uint32_t count, uint64_t baseline) {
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
    status = NovaExtensionHost_InvokeEntry(&g->host, &info, g->image.entry);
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
