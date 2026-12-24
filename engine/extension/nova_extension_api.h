#ifndef NOVA_EXTENSION_API_H
#define NOVA_EXTENSION_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __cplusplus
#define NOVA_EXT_NULL nullptr
#define NOVA_EXT_CAST(type, expr) static_cast<type>(expr)
#define NOVA_EXT_FIELD_SIZE(struct_type, field_name) (sizeof(struct_type::field_name))
#else
#define NOVA_EXT_NULL NULL
#define NOVA_EXT_CAST(type, expr) ((type)(expr))
#define NOVA_EXT_FIELD_SIZE(struct_type, field_name) (sizeof(((const struct_type*)0)->field_name))
#endif

/* Pure C99 extension ABI (ABI-01..04, docs/scripting.md §4). */
#define NOVA_EXT_ABI_MAJOR 1u
#define NOVA_EXT_ABI_MINOR 0u
#define NOVA_EXT_ABI_PACK_VERSION(major_ver, minor_ver) \
    ((NOVA_EXT_CAST(uint64_t, NOVA_EXT_CAST(uint32_t, (major_ver))) << 32) | \
     NOVA_EXT_CAST(uint64_t, NOVA_EXT_CAST(uint32_t, (minor_ver))))
#define NOVA_EXT_ABI_CURRENT_PACKED NOVA_EXT_ABI_PACK_VERSION(NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR)

/* Strict C99/C++20 prefix size and field-coverage helpers (zero OOB reads on short prefixes). */
#define NOVA_EXT_FIELD_END_OFFSET(struct_type, field_name) \
    (offsetof(struct_type, field_name) + NOVA_EXT_FIELD_SIZE(struct_type, field_name))
#define NOVA_EXT_STRUCT_HAS_FIELD(struct_size_bytes, struct_type, field_name) \
    (NOVA_EXT_CAST(size_t, (struct_size_bytes)) >= NOVA_EXT_FIELD_END_OFFSET(struct_type, field_name))

/* Status codes are fixed int32_t values; no C++ bool crosses the boundary. */
#define NOVA_EXT_OK 0
#define NOVA_EXT_ERR_INVALID_ARGUMENT 1
#define NOVA_EXT_ERR_NOT_FOUND 2
#define NOVA_EXT_ERR_ALREADY_EXISTS 3
#define NOVA_EXT_ERR_OUT_OF_CAPACITY 4
#define NOVA_EXT_ERR_INVALID_STATE 5
#define NOVA_EXT_ERR_ABI_MISMATCH 6
#define NOVA_EXT_ERR_MISSING_SYMBOL 7
#define NOVA_EXT_ERR_CROSS_DOMAIN 8
#define NOVA_EXT_ERR_BUFFER_TOO_SMALL 9
#define NOVA_EXT_ERR_INVALID_ENCODING 10
#define NOVA_EXT_ERR_INVALID_TOKEN 11
#define NOVA_EXT_ERR_SHORT_STRUCT 12
#define NOVA_EXT_ERR_OUT_OF_MEMORY 13
#define NOVA_EXT_ERR_ABI_MAJOR_MISMATCH 14
#define NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED 15
#define NOVA_EXT_ERR_CAPABILITY_MISSING 16
#define NOVA_EXT_ERR_DEPENDENCY_MISSING 17
#define NOVA_EXT_ERR_DEPENDENCY_CYCLE 18
#define NOVA_EXT_ERR_DEPENDENCY_IN_USE 19
#define NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED 20
#define NOVA_EXT_ERR_UPGRADE_IMPORT_FAILED 21
#define NOVA_EXT_ERR_UPGRADE_ROLLBACK_FAILED 22
#define NOVA_EXT_STATUS_MIN NOVA_EXT_OK
#define NOVA_EXT_STATUS_MAX NOVA_EXT_ERR_UPGRADE_ROLLBACK_FAILED

/* Host capability bitmask flags for cross-version negotiation. */
#define NOVA_HOST_CAP_LANGUAGE_REGISTRY (1u << 0)
#define NOVA_HOST_CAP_VALUE_API (1u << 1)
#define NOVA_HOST_CAP_DOMAIN_ALLOC (1u << 2)
#define NOVA_HOST_CAP_DEBUG_TRACE (1u << 3)
#define NOVA_HOST_CAP_STATE_MIGRATION (1u << 4)
#define NOVA_HOST_CAP_HOT_RELOAD (1u << 5)
#define NOVA_HOST_CAP_TELEMETRY (1u << 6)
#define NOVA_HOST_CAP_ASYNC_FENCE (1u << 7)
#define NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE (1u << 8)

#define NOVA_HOST_CAP_DEFAULT_MASK \
    (NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_VALUE_API | NOVA_HOST_CAP_DOMAIN_ALLOC | \
     NOVA_HOST_CAP_DEBUG_TRACE | NOVA_HOST_CAP_STATE_MIGRATION | NOVA_HOST_CAP_HOT_RELOAD | \
     NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE)

#define NOVA_HOST_CAP_KNOWN_MASK \
    (NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_VALUE_API | NOVA_HOST_CAP_DOMAIN_ALLOC | \
     NOVA_HOST_CAP_DEBUG_TRACE | NOVA_HOST_CAP_STATE_MIGRATION | NOVA_HOST_CAP_HOT_RELOAD | \
     NOVA_HOST_CAP_TELEMETRY | NOVA_HOST_CAP_ASYNC_FENCE | NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE)

/* Optional feature flags negotiable between host and plugin. */
#define NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT (1u << 0)
#define NOVA_EXT_OPT_FEAT_INCREMENTAL_IMPORT (1u << 1)
#define NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS (1u << 2)
#define NOVA_EXT_OPT_FEAT_STRICT_SANDBOX (1u << 3)
#define NOVA_EXT_OPT_FEAT_KNOWN_MASK \
    (NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT | NOVA_EXT_OPT_FEAT_INCREMENTAL_IMPORT | \
     NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS | NOVA_EXT_OPT_FEAT_STRICT_SANDBOX)

/* Language capability bit flags. */
#define NOVA_LANG_CAP_COMPILE_SOURCE (1u << 0)
#define NOVA_LANG_CAP_STATIC_TYPING (1u << 1)
#define NOVA_LANG_CAP_HOT_RELOAD (1u << 2)
#define NOVA_LANG_CAP_STATE_MIGRATION (1u << 3)
#define NOVA_LANG_CAP_MULTITHREADED (1u << 4)
#define NOVA_LANG_CAP_DEBUG_TRACE (1u << 5)
#define NOVA_LANG_CAP_KNOWN_MASK \
    (NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_STATIC_TYPING | NOVA_LANG_CAP_HOT_RELOAD | \
     NOVA_LANG_CAP_STATE_MIGRATION | NOVA_LANG_CAP_MULTITHREADED | NOVA_LANG_CAP_DEBUG_TRACE)

/* Value kinds for NovaValue; Strings are borrowed UTF-8 (ptr + byte length). */
#define NOVA_VALUE_KIND_NIL 0u
#define NOVA_VALUE_KIND_BOOL 1u
#define NOVA_VALUE_KIND_INT64 2u
#define NOVA_VALUE_KIND_FLOAT64 3u
#define NOVA_VALUE_KIND_STRING 4u
#define NOVA_VALUE_KIND_MAX NOVA_VALUE_KIND_STRING

typedef struct NovaValue {
    uint32_t kind;
    uint32_t flags;
    int64_t int_value;
    double float_value;
    const char* string_data;
    uint32_t string_length;
    uint32_t reserved;
} NovaValue;

typedef void (*NovaProcFn)(void);
typedef NovaProcFn (*NovaGetProcAddressFn)(const char* proc_name);

typedef struct NovaExtensionInitInfo {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    NovaGetProcAddressFn get_proc_address;
    void* library_token;
    /* Optional trailing fields appended after the required prefix. */
    uint32_t host_features;
    uint32_t reserved0;
} NovaExtensionInitInfo;

/* A compatible short prefix covers everything through library_token. */
#define NOVA_EXT_INIT_INFO_REQUIRED_SIZE (offsetof(NovaExtensionInitInfo, host_features))

typedef int32_t (*NovaExtensionEntryFn)(const NovaExtensionInitInfo* init_info);

typedef void* (*NovaLanguageCreateFn)(void* user_data);
typedef void (*NovaLanguageDestroyFn)(void* instance, void* user_data);
typedef int32_t (*NovaLanguageCallFn)(void* instance, void* user_data, const char* method_name,
                                      uint32_t method_len, const NovaValue* args, uint32_t arg_count,
                                      NovaValue* out_result);
typedef int32_t (*NovaLanguageGetFn)(void* instance, void* user_data, const char* property_name,
                                     uint32_t property_len, NovaValue* out_value);
typedef int32_t (*NovaLanguageSetFn)(void* instance, void* user_data, const char* property_name,
                                     uint32_t property_len, const NovaValue* value);
typedef int32_t (*NovaLanguageSnapshotFn)(void* instance, void* user_data, uint8_t* out_bytes,
                                          uint32_t out_capacity, uint32_t* out_written);
typedef int32_t (*NovaLanguageRestoreFn)(void* instance, void* user_data, const uint8_t* bytes,
                                         uint32_t byte_count);

/* Length-prefixed static language table submitted through the host. */
typedef struct NovaLanguageTableV1 {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t capabilities;
    const char* language_name;
    uint32_t language_name_len;
    const char* extension;
    uint32_t extension_len;
    void* user_data;
    NovaLanguageCreateFn create;
    NovaLanguageDestroyFn destroy;
    NovaLanguageCallFn call;
    NovaLanguageGetFn get;
    NovaLanguageSetFn set;
    NovaLanguageSnapshotFn snapshot;
    NovaLanguageRestoreFn restore;
} NovaLanguageTableV1;

#define NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE NOVA_EXT_FIELD_END_OFFSET(NovaLanguageTableV1, restore)

/* Host functions resolved through get_proc_address. Each name has one exact C
 * prototype so wasm32 callers can cast back without guessing signatures. */
typedef int32_t (*NovaLanguageRegisterFn)(void* library_token, const NovaLanguageTableV1* table);
typedef int32_t (*NovaValueCloneFn)(void* library_token, NovaValue* dst, const NovaValue* src);
typedef int32_t (*NovaValueReleaseFn)(void* library_token, NovaValue* value);
typedef int32_t (*NovaReportErrorFn)(void* library_token, const char* utf8, uint32_t len, int32_t status);
typedef int32_t (*NovaAllocFn)(void* library_token, uint32_t owner_domain, uint32_t size_bytes,
                               uint32_t alignment, void** out_ptr);
typedef int32_t (*NovaFreeFn)(void* library_token, uint32_t caller_domain, void* ptr);
typedef void (*NovaDebugTraceFn)(void* library_token, const char* utf8, uint32_t len);

/* Host-side capability query (GetProcAddress style). */
NovaProcFn nova_extension_host_get_proc(const char* proc_name);

/* Host functions reached by extensions via get_proc_address. */
int32_t nova_language_register_v1(void* library_token, const NovaLanguageTableV1* table);
int32_t nova_value_clone_v1(void* library_token, NovaValue* dst, const NovaValue* src);
int32_t nova_value_release_v1(void* library_token, NovaValue* value);
int32_t nova_report_error_v1(void* library_token, const char* utf8, uint32_t len, int32_t status);
int32_t nova_alloc_v1(void* library_token, uint32_t owner_domain, uint32_t size_bytes, uint32_t alignment,
                      void** out_ptr);
int32_t nova_free_v1(void* library_token, uint32_t caller_domain, void* ptr);
void nova_debug_trace_v1(void* library_token, const char* utf8, uint32_t len);

/* Host runtime for ABI-01..04 tests and static/dynamic registration. */
#define NOVA_EXT_MAX_LANGUAGES 8u
#define NOVA_EXT_MAX_ALLOCATIONS 64u
#define NOVA_EXT_MAX_LANGUAGE_NAME 63u
#define NOVA_EXT_MAX_EXTENSION_LENGTH 15u
#define NOVA_EXT_DIAGNOSTIC_CAPACITY 256u
#define NOVA_EXT_HOST_MAGIC UINT64_C(0x4E4F5641484F5354)
#define NOVA_EXT_TOKEN_MAGIC UINT64_C(0x4E4F5641544F4B45)

typedef struct NovaExtensionHost NovaExtensionHost;

typedef struct NovaExtensionToken {
    uint64_t magic;
    NovaExtensionHost* host;
    uint64_t generation;
} NovaExtensionToken;

typedef struct NovaLanguageAllocation {
    uint32_t in_use;
    uint32_t owner_domain;
    uint32_t size_bytes;
    uint32_t alignment;
    void* user_ptr;
    void* base_ptr;
} NovaLanguageAllocation;

typedef struct NovaRegisteredLanguage {
    uint32_t in_use;
    uint32_t name_length;
    uint32_t extension_length;
    NovaLanguageTableV1 table;
    char name[NOVA_EXT_MAX_LANGUAGE_NAME + 1u];
    char extension[NOVA_EXT_MAX_EXTENSION_LENGTH + 1u];
    uint64_t registration_order;
} NovaRegisteredLanguage;

struct NovaExtensionHost {
    uint64_t magic;
    uint64_t token_generation;
    NovaExtensionToken* active_token;
    uint32_t registered_count;
    uint64_t next_registration_order;
    uint32_t active_alloc_count;
    uint32_t active_alloc_bytes;
    uint32_t trace_count;
    int32_t last_status;
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaRegisteredLanguage languages[NOVA_EXT_MAX_LANGUAGES];
    NovaLanguageAllocation allocations[NOVA_EXT_MAX_ALLOCATIONS];
};

void NovaExtensionHost_Init(NovaExtensionHost* host);
NovaExtensionToken* NovaExtensionHost_IssueToken(NovaExtensionHost* host, NovaExtensionToken* storage);
void NovaExtensionHost_RevokeToken(NovaExtensionHost* host, NovaExtensionToken* token);
void NovaExtensionHost_FillInitInfo(NovaExtensionHost* host, NovaExtensionToken* token,
                                    NovaExtensionInitInfo* out_info);
int32_t NovaExtensionHost_InvokeEntry(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                      NovaExtensionEntryFn entry);
int32_t NovaExtensionHost_QueryProc(NovaExtensionHost* host, const char* proc_name, NovaProcFn* out_proc);
const NovaLanguageTableV1* NovaExtensionHost_FindLanguage(const NovaExtensionHost* host, const char* name,
                                                         uint32_t name_length);
int32_t NovaExtensionHost_UnregisterLanguage(NovaExtensionHost* host, const char* name, uint32_t name_length);
const char* NovaExtensionHost_Diagnostic(const NovaExtensionHost* host);
void NovaExtensionHost_ClearDiagnostic(NovaExtensionHost* host);
uint32_t NovaExtensionHost_ActiveAllocCount(const NovaExtensionHost* host);
uint32_t NovaExtensionHost_ActiveAllocBytes(const NovaExtensionHost* host);
uint32_t NovaExtensionHost_TraceCount(const NovaExtensionHost* host);
NovaExtensionToken* NovaExtensionHost_ActiveToken(NovaExtensionHost* host);

/* ---- C21 Structured capability & ABI-version range negotiation ---- */
typedef struct NovaAbiVersion {
    uint32_t major;
    uint32_t minor;
} NovaAbiVersion;

typedef struct NovaExtensionHostProfile {
    uint32_t struct_size;
    NovaAbiVersion host_abi;
    uint32_t host_capabilities;
    uint32_t optional_features;
} NovaExtensionHostProfile;

#define NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE \
    NOVA_EXT_FIELD_END_OFFSET(NovaExtensionHostProfile, optional_features)

typedef struct NovaPluginContract {
    uint32_t struct_size;
    NovaAbiVersion min_host_abi;
    NovaAbiVersion max_host_abi;
    uint32_t required_capabilities;
    uint32_t optional_features;
} NovaPluginContract;

#define NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE \
    NOVA_EXT_FIELD_END_OFFSET(NovaPluginContract, optional_features)

typedef struct NovaNegotiationResult {
    int32_t status;
    NovaAbiVersion negotiated_abi;
    uint32_t missing_capabilities;
    uint32_t negotiated_optional_features;
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
} NovaNegotiationResult;

void NovaExtensionHost_FillDefaultProfile(NovaExtensionHostProfile* out_profile);
int32_t NovaExtension_NegotiateContract(const NovaExtensionHostProfile* host_profile,
                                        const NovaPluginContract* plugin_contract,
                                        NovaNegotiationResult* out_result);
int32_t NovaExtensionHost_InvokeEntryNegotiated(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                                const NovaExtensionHostProfile* host_profile,
                                                const NovaPluginContract* plugin_contract,
                                                NovaExtensionEntryFn entry,
                                                NovaNegotiationResult* out_result);

/* ---- Strict C99 / C++20 inline ABI version, size, and reserved-field helpers ---- */
static inline NovaAbiVersion NovaAbiVersion_Make(uint32_t major_ver, uint32_t minor_ver) {
    NovaAbiVersion ver;
    ver.major = major_ver;
    ver.minor = minor_ver;
    return ver;
}

static inline int32_t NovaAbiVersion_Compare(NovaAbiVersion left, NovaAbiVersion right) {
    if (left.major != right.major) {
        return left.major < right.major ? -1 : 1;
    }
    if (left.minor != right.minor) {
        return left.minor < right.minor ? -1 : 1;
    }
    return 0;
}

static inline uint32_t NovaAbiVersion_IsCompatible(NovaAbiVersion host_abi, NovaAbiVersion required_abi) {
    return (host_abi.major == required_abi.major && host_abi.minor >= required_abi.minor) ? 1u : 0u;
}

static inline uint32_t NovaAbiVersion_IsInRange(NovaAbiVersion host_abi, NovaAbiVersion min_abi,
                                                NovaAbiVersion max_abi) {
    if (NovaAbiVersion_Compare(min_abi, max_abi) > 0) {
        return 0u;
    }
    return (NovaAbiVersion_Compare(host_abi, min_abi) >= 0 &&
            NovaAbiVersion_Compare(host_abi, max_abi) <= 0)
               ? 1u
               : 0u;
}

static inline uint32_t NovaExt_ReadStructSize(const void* struct_ptr) {
    if (struct_ptr == NOVA_EXT_NULL) {
        return 0u;
    }
    return *NOVA_EXT_CAST(const uint32_t*, struct_ptr);
}

static inline uint32_t NovaExt_IsStructSizeValid(uint32_t struct_size, size_t required_size) {
    return (NOVA_EXT_CAST(size_t, struct_size) >= required_size) ? 1u : 0u;
}

static inline size_t NovaExt_ClampedPrefixSize(uint32_t struct_size, size_t receiver_capacity) {
    size_t declared = NOVA_EXT_CAST(size_t, struct_size);
    return declared < receiver_capacity ? declared : receiver_capacity;
}

static inline uint32_t NovaExtensionInitInfo_HasHostFeatures(const NovaExtensionInitInfo* info) {
    uint32_t struct_size;
    if (info == NOVA_EXT_NULL) {
        return 0u;
    }
    struct_size = NovaExt_ReadStructSize(info);
    return NOVA_EXT_STRUCT_HAS_FIELD(struct_size, NovaExtensionInitInfo, host_features) ? 1u : 0u;
}

static inline uint32_t NovaExtensionInitInfo_HostFeatures(const NovaExtensionInitInfo* info) {
    const unsigned char* bytes;
    if (NovaExtensionInitInfo_HasHostFeatures(info) == 0u) {
        return 0u;
    }
    bytes = NOVA_EXT_CAST(const unsigned char*, NOVA_EXT_CAST(const void*, info));
    return *NOVA_EXT_CAST(const uint32_t*,
                          NOVA_EXT_CAST(const void*, bytes + offsetof(NovaExtensionInitInfo, host_features)));
}

static inline uint32_t NovaExtensionInitInfo_ReservedZero(const NovaExtensionInitInfo* info) {
    uint32_t struct_size;
    const unsigned char* bytes;
    if (info == NOVA_EXT_NULL) {
        return 0u;
    }
    struct_size = NovaExt_ReadStructSize(info);
    if (!NOVA_EXT_STRUCT_HAS_FIELD(struct_size, NovaExtensionInitInfo, reserved0)) {
        return 1u;
    }
    bytes = NOVA_EXT_CAST(const unsigned char*, NOVA_EXT_CAST(const void*, info));
    return *NOVA_EXT_CAST(const uint32_t*,
                          NOVA_EXT_CAST(const void*, bytes + offsetof(NovaExtensionInitInfo, reserved0))) == 0u
               ? 1u
               : 0u;
}

static inline int32_t NovaExtensionInitInfo_ValidatePrefix(const NovaExtensionInitInfo* info,
                                                           uint32_t expected_major,
                                                           uint32_t max_minor) {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    const unsigned char* bytes;
    NovaGetProcAddressFn get_proc;
    void* token;
    if (info == NOVA_EXT_NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    struct_size = NovaExt_ReadStructSize(info);
    if (NovaExt_IsStructSizeValid(struct_size, NOVA_EXT_INIT_INFO_REQUIRED_SIZE) == 0u) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    bytes = NOVA_EXT_CAST(const unsigned char*, NOVA_EXT_CAST(const void*, info));
    abi_major = *NOVA_EXT_CAST(const uint32_t*,
                               NOVA_EXT_CAST(const void*, bytes + offsetof(NovaExtensionInitInfo, abi_major)));
    abi_minor = *NOVA_EXT_CAST(const uint32_t*,
                               NOVA_EXT_CAST(const void*, bytes + offsetof(NovaExtensionInitInfo, abi_minor)));
    if (abi_major != expected_major || abi_minor > max_minor) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    get_proc = *NOVA_EXT_CAST(const NovaGetProcAddressFn*,
                              NOVA_EXT_CAST(const void*, bytes + offsetof(NovaExtensionInitInfo, get_proc_address)));
    token = *NOVA_EXT_CAST(void* const*,
                           NOVA_EXT_CAST(const void*, bytes + offsetof(NovaExtensionInitInfo, library_token)));
    if (get_proc == NOVA_EXT_NULL || token == NOVA_EXT_NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (NovaExtensionInitInfo_ReservedZero(info) == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    return NOVA_EXT_OK;
}

static inline uint32_t NovaValue_IsValidKind(uint32_t kind) {
    return kind <= NOVA_VALUE_KIND_MAX ? 1u : 0u;
}

static inline uint32_t NovaValue_ReservedZero(const NovaValue* value) {
    return (value != NOVA_EXT_NULL && value->reserved == 0u) ? 1u : 0u;
}

static inline uint32_t NovaValue_IsWellFormed(const NovaValue* value) {
    if (value == NOVA_EXT_NULL || NovaValue_IsValidKind(value->kind) == 0u || value->reserved != 0u) {
        return 0u;
    }
    if (value->kind == NOVA_VALUE_KIND_STRING && value->string_length > 0u &&
        value->string_data == NOVA_EXT_NULL) {
        return 0u;
    }
    return 1u;
}

static inline int32_t NovaLanguageTableV1_ValidateHeader(const NovaLanguageTableV1* table,
                                                         uint32_t expected_major,
                                                         uint32_t max_minor) {
    uint32_t struct_size;
    if (table == NOVA_EXT_NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    struct_size = NovaExt_ReadStructSize(table);
    if (NovaExt_IsStructSizeValid(struct_size, NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE) == 0u) {
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (table->abi_major != expected_major || table->abi_minor > max_minor) {
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    return NOVA_EXT_OK;
}

static inline uint32_t NovaExtensionHostProfile_IsSizeValid(const NovaExtensionHostProfile* profile) {
    return (profile != NOVA_EXT_NULL &&
            NovaExt_IsStructSizeValid(NovaExt_ReadStructSize(profile), NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE) != 0u)
               ? 1u
               : 0u;
}

static inline uint32_t NovaPluginContract_IsSizeValid(const NovaPluginContract* contract) {
    return (contract != NOVA_EXT_NULL &&
            NovaExt_IsStructSizeValid(NovaExt_ReadStructSize(contract), NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE) != 0u)
               ? 1u
               : 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* NOVA_EXTENSION_API_H */
