#ifndef NOVA_ABI_COMPAT_HOST_V1X_H
#define NOVA_ABI_COMPAT_HOST_V1X_H

#include "abi_v1_versions.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NOVA_COMPAT_HOST_MAGIC UINT64_C(0x4E4F564148563158)
#define NOVA_COMPAT_TOKEN_MAGIC UINT64_C(0x4E4F564154563158)

typedef struct NovaCompatHostV1X NovaCompatHostV1X;

typedef struct NovaCompatTokenV1X {
    uint64_t magic;
    NovaCompatHostV1X* host;
    uint64_t generation;
} NovaCompatTokenV1X;

typedef struct NovaCompatRegisteredLanguageV1X {
    uint32_t in_use;
    uint32_t name_length;
    uint32_t extension_length;
    uint32_t submitted_struct_size;
    NovaLanguageTableV1_2 table;
    char name[NOVA_EXT_MAX_LANGUAGE_NAME + 1u];
    char extension[NOVA_EXT_MAX_EXTENSION_LENGTH + 1u];
} NovaCompatRegisteredLanguageV1X;

struct NovaCompatHostV1X {
    uint64_t magic;
    uint32_t abi_minor;
    uint32_t table_capacity_bytes;
    uint64_t token_generation;
    NovaCompatTokenV1X* active_token;
    uint32_t registered_count;
    uint32_t active_alloc_count;
    uint32_t active_alloc_bytes;
    uint32_t trace_count;
    uint32_t telemetry_count;
    int64_t telemetry_sum;
    uint32_t fence_count;
    uint64_t last_fence_id;
    uint32_t session_epoch;
    int32_t last_status;
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaCompatRegisteredLanguageV1X languages[NOVA_EXT_MAX_LANGUAGES];
    NovaLanguageAllocation allocations[NOVA_EXT_MAX_ALLOCATIONS];
};

/* Compile-time magic, alignment, and size guards for v1.x test host structures. */
NOVA_ABI_V1_STATIC_ASSERT(NOVA_COMPAT_HOST_MAGIC != 0u && NOVA_COMPAT_TOKEN_MAGIC != 0u &&
                          NOVA_COMPAT_HOST_MAGIC != NOVA_COMPAT_TOKEN_MAGIC &&
                          NOVA_COMPAT_HOST_MAGIC != NOVA_EXT_HOST_MAGIC &&
                          NOVA_COMPAT_TOKEN_MAGIC != NOVA_EXT_TOKEN_MAGIC,
                          host_v1x_magic_unique);

NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaCompatTokenV1X, HostV1XToken);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaCompatRegisteredLanguageV1X, HostV1XRegLang);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaCompatHostV1X, HostV1X);

NOVA_ABI_V1_STATIC_ASSERT(sizeof(NovaCompatTokenV1X) == 24u &&
                          sizeof(NovaCompatTokenV1X) == sizeof(NovaExtensionToken) &&
                          NOVA_ABI_V1_ALIGNOF(NovaCompatTokenV1X, HostV1XToken) == 8u &&
                          offsetof(NovaCompatTokenV1X, magic) == 0u &&
                          offsetof(NovaCompatTokenV1X, host) == 8u &&
                          offsetof(NovaCompatTokenV1X, generation) == 16u,
                          host_v1x_token_layout);

NOVA_ABI_V1_STATIC_ASSERT(NOVA_EXT_FIELD_SIZE(NovaCompatRegisteredLanguageV1X, table) ==
                          sizeof(NovaLanguageTableV1_2) &&
                          NOVA_ABI_V1_ALIGNOF(NovaCompatRegisteredLanguageV1X, HostV1XRegLang) >=
                          NOVA_ABI_V1_ALIGNOF(NovaLanguageTableV1_2, LanguageTableV1_2) &&
                          NOVA_EXT_FIELD_SIZE(NovaCompatRegisteredLanguageV1X, name) ==
                          NOVA_EXT_MAX_LANGUAGE_NAME + 1u &&
                          NOVA_EXT_FIELD_SIZE(NovaCompatRegisteredLanguageV1X, extension) ==
                          NOVA_EXT_MAX_EXTENSION_LENGTH + 1u,
                          host_v1x_registered_language_layout);

NOVA_ABI_V1_STATIC_ASSERT(offsetof(NovaCompatHostV1X, magic) == 0u &&
                          NOVA_EXT_FIELD_SIZE(NovaCompatHostV1X, diagnostic) == NOVA_EXT_DIAGNOSTIC_CAPACITY &&
                          NOVA_EXT_FIELD_SIZE(NovaCompatHostV1X, languages) ==
                          NOVA_EXT_MAX_LANGUAGES * sizeof(NovaCompatRegisteredLanguageV1X) &&
                          NOVA_EXT_FIELD_SIZE(NovaCompatHostV1X, allocations) ==
                          NOVA_EXT_MAX_ALLOCATIONS * sizeof(NovaLanguageAllocation),
                          host_v1x_struct_layout);

NovaProcFn nova_host_v11_get_proc(const char* proc_name);
NovaProcFn nova_host_v12_get_proc(const char* proc_name);

void NovaCompatHostV1X_Init(NovaCompatHostV1X* host, uint32_t abi_minor);
NovaCompatTokenV1X* NovaCompatHostV1X_IssueToken(NovaCompatHostV1X* host, NovaCompatTokenV1X* storage);
void NovaCompatHostV1X_RevokeToken(NovaCompatHostV1X* host, NovaCompatTokenV1X* token);
void NovaCompatHostV1X_FillInitInfoV1_1(NovaCompatHostV1X* host, NovaCompatTokenV1X* token,
                                        NovaExtensionInitInfoV1_1* out_info);
void NovaCompatHostV1X_FillInitInfoV1_2(NovaCompatHostV1X* host, NovaCompatTokenV1X* token,
                                        NovaExtensionInitInfoV1_2* out_info);
int32_t NovaCompatHostV1X_InvokeEntry(NovaCompatHostV1X* host, const NovaExtensionInitInfo* info,
                                      NovaExtensionEntryFn entry);
const NovaLanguageTableV1_2* NovaCompatHostV1X_FindLanguage(const NovaCompatHostV1X* host, const char* name,
                                                            uint32_t name_length);
int32_t NovaCompatHostV1X_UnregisterLanguage(NovaCompatHostV1X* host, const char* name, uint32_t name_length);

/* Direct proc entrypoints for negative token/rejection testing. */
int32_t nova_v1x_language_register_v1(void* library_token, const NovaLanguageTableV1* table);
int32_t nova_v1x_telemetry_mark_v1_1(void* library_token, uint32_t tag, int64_t value);
int32_t nova_v1x_async_fence_v1_2(void* library_token, uint64_t fence_id, uint32_t* out_epoch);

#ifdef __cplusplus
}
#endif

#endif /* NOVA_ABI_COMPAT_HOST_V1X_H */
