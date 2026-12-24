#include "abi_v1_versions.h"
#include "host_v1x_c99.h"
#include "nova_extension_reload.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* C99 compile-time static assertion without C11 _Static_assert. */
#define NOVA_C99_JOIN2(a, b) a##b
#define NOVA_C99_JOIN(a, b) NOVA_C99_JOIN2(a, b)
#define NOVA_C99_STATIC_ASSERT(cond, label) \
    typedef char NOVA_C99_JOIN(nova_c99_static_assert_, label)[(cond) ? 1 : -1]

/* Portable ISO C99 alignment probe without C11 _Alignof or unnamed struct inside offsetof. */
#define NOVA_C99_DEFINE_ALIGN_PROBE(type, tag) \
    typedef struct NOVA_C99_JOIN(NovaC99AlignProbe_, tag) { \
        char pad; \
        type value; \
    } NOVA_C99_JOIN(NovaC99AlignProbe_, tag)

#define NOVA_C99_ALIGNOF(tag) offsetof(NOVA_C99_JOIN(NovaC99AlignProbe_, tag), value)

#define NOVA_ASSERT_ALIGN_VALID(type, tag)                                                           \
    NOVA_C99_DEFINE_ALIGN_PROBE(type, tag);                                                          \
    NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(tag) != 0u &&                                            \
                           (NOVA_C99_ALIGNOF(tag) & (NOVA_C99_ALIGNOF(tag) - 1u)) == 0u,             \
                           NOVA_C99_JOIN(align_pow2_, tag));                                         \
    NOVA_C99_STATIC_ASSERT((sizeof(type) % NOVA_C99_ALIGNOF(tag)) == 0u,                             \
                           NOVA_C99_JOIN(align_div_, tag))

#define NOVA_ASSERT_SAME_FIELD(t1, t2, field, label)                                                 \
    NOVA_C99_STATIC_ASSERT(offsetof(t1, field) == offsetof(t2, field), NOVA_C99_JOIN(off_, label));  \
    NOVA_C99_STATIC_ASSERT(sizeof(((const t1*)0)->field) == sizeof(((const t2*)0)->field),           \
                           NOVA_C99_JOIN(sz_, label))

#define NOVA_IS_POW2_U32(val) ((val) != 0u && (((val) & ((val) - 1u)) == 0u))

/* ---- Freeze NovaExtensionInitInfo v1.0 -> v1.1 -> v1.2 prefix ----------- */
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, struct_size, i11_struct_size);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, abi_major, i11_abi_major);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, abi_minor, i11_abi_minor);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, get_proc_address, i11_get_proc);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, library_token, i11_token);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, host_features, i11_features);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, reserved0, i11_reserved0);

NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, struct_size, i12_struct_size);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, abi_major, i12_abi_major);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, abi_minor, i12_abi_minor);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, get_proc_address, i12_get_proc);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, library_token, i12_token);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, host_features, i12_features);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, reserved0, i12_reserved0);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, host_v11_flags, i12_v11_flags);
NOVA_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, reserved_v11, i12_reserved_v11);

NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE ==
                       offsetof(NovaExtensionInitInfo, library_token) + sizeof(void*), init_req_through_token);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE ==
                       NOVA_EXT_FIELD_END_OFFSET(NovaExtensionInitInfo, library_token), init_req_matches_end);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE < sizeof(NovaExtensionInitInfo), init_req_lt_v10);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfo) < sizeof(NovaExtensionInitInfoV1_1), init_v10_lt_v11);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_1) < sizeof(NovaExtensionInitInfoV1_2), init_v11_lt_v12);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfoV1_1, host_v11_flags) >= sizeof(NovaExtensionInitInfo),
                       init_v11_tail_after_v10);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfoV1_2, session_epoch) >= sizeof(NovaExtensionInitInfoV1_1),
                       init_v12_tail_after_v11);
NOVA_C99_STATIC_ASSERT(!NOVA_EXT_STRUCT_HAS_FIELD(NOVA_EXT_INIT_INFO_REQUIRED_SIZE, NovaExtensionInitInfo,
                                                  host_features),
                       init_short_lacks_features);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_STRUCT_HAS_FIELD(sizeof(NovaExtensionInitInfo), NovaExtensionInitInfo, reserved0),
                       init_v10_has_reserved0);
NOVA_C99_STATIC_ASSERT(!NOVA_EXT_STRUCT_HAS_FIELD(sizeof(NovaExtensionInitInfo), NovaExtensionInitInfoV1_1,
                                                  host_v11_flags),
                       init_v10_lacks_v11_flags);

/* ---- Freeze NovaLanguageTableV1 v1.0 -> v1.1 -> v1.2 prefix ------------- */
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, struct_size, t11_struct_size);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, abi_major, t11_abi_major);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, abi_minor, t11_abi_minor);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, capabilities, t11_capabilities);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, language_name, t11_lang_name);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, language_name_len, t11_lang_len);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, extension, t11_ext);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, extension_len, t11_ext_len);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, user_data, t11_user_data);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, create, t11_create);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, destroy, t11_destroy);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, call, t11_call);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, get, t11_get);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, set, t11_set);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, snapshot, t11_snapshot);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, restore, t11_restore);

NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, struct_size, t12_struct_size);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, abi_major, t12_abi_major);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, abi_minor, t12_abi_minor);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, capabilities, t12_capabilities);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, language_name, t12_lang_name);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, language_name_len, t12_lang_len);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, extension, t12_ext);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, extension_len, t12_ext_len);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, user_data, t12_user_data);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, create, t12_create);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, destroy, t12_destroy);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, call, t12_call);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, get, t12_get);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, set, t12_set);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, snapshot, t12_snapshot);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, restore, t12_restore);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, hot_reload_protocol, t12_hr_proto);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, reserved_v11, t12_reserved_v11);
NOVA_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, on_hot_reload, t12_on_hr);

NOVA_C99_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == sizeof(NovaLanguageTableV1), table_req_eq_v10);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1) < sizeof(NovaLanguageTableV1_1), table_v10_lt_v11);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_1) < sizeof(NovaLanguageTableV1_2), table_v11_lt_v12);
NOVA_C99_STATIC_ASSERT(offsetof(NovaLanguageTableV1_1, hot_reload_protocol) >= sizeof(NovaLanguageTableV1),
                       table_v11_tail_after_v10);
NOVA_C99_STATIC_ASSERT(offsetof(NovaLanguageTableV1_2, memory_budget_bytes) >= sizeof(NovaLanguageTableV1_1),
                       table_v12_tail_after_v11);

/* ---- Alignment & layout probes for all public C99 ABI structs ----------- */
NOVA_ASSERT_ALIGN_VALID(NovaValue, NovaValue);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionInitInfo, NovaExtensionInitInfo);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_1);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionInitInfoV1_2, NovaExtensionInitInfoV1_2);
NOVA_ASSERT_ALIGN_VALID(NovaLanguageTableV1, NovaLanguageTableV1);
NOVA_ASSERT_ALIGN_VALID(NovaLanguageTableV1_1, NovaLanguageTableV1_1);
NOVA_ASSERT_ALIGN_VALID(NovaLanguageTableV1_2, NovaLanguageTableV1_2);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionToken, NovaExtensionToken);
NOVA_ASSERT_ALIGN_VALID(NovaLanguageAllocation, NovaLanguageAllocation);
NOVA_ASSERT_ALIGN_VALID(NovaRegisteredLanguage, NovaRegisteredLanguage);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionHost, NovaExtensionHost);
NOVA_ASSERT_ALIGN_VALID(NovaAbiVersion, NovaAbiVersion);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionHostProfile, NovaExtensionHostProfile);
NOVA_ASSERT_ALIGN_VALID(NovaPluginContract, NovaPluginContract);
NOVA_ASSERT_ALIGN_VALID(NovaNegotiationResult, NovaNegotiationResult);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionIdentity, NovaExtensionIdentity);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionImage, NovaExtensionImage);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionState, NovaExtensionState);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionLease, NovaExtensionLease);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionPin, NovaExtensionPin);
NOVA_ASSERT_ALIGN_VALID(NovaExtensionSlot, NovaExtensionSlot);
NOVA_ASSERT_ALIGN_VALID(NovaPluginDependency, NovaPluginDependency);
NOVA_ASSERT_ALIGN_VALID(NovaPluginDescriptor, NovaPluginDescriptor);
NOVA_ASSERT_ALIGN_VALID(NovaUpgradeRequest, NovaUpgradeRequest);
NOVA_ASSERT_ALIGN_VALID(NovaUpgradeResult, NovaUpgradeResult);

/* Pointer-width-invariant struct layouts (identical on x64 and wasm32). */
NOVA_C99_STATIC_ASSERT(sizeof(NovaValue) == 40u, value_size_40);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaValue) == 8u, value_align_8);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, kind) == 0u, value_kind_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, flags) == 4u, value_flags_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, int_value) == 8u, value_int_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, float_value) == 16u, value_float_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, string_data) == 24u, value_str_off);

NOVA_C99_STATIC_ASSERT(sizeof(NovaAbiVersion) == 8u, abi_ver_size_8);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaAbiVersion) == 4u, abi_ver_align_4);
NOVA_C99_STATIC_ASSERT(offsetof(NovaAbiVersion, major) == 0u, abi_ver_major_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaAbiVersion, minor) == 4u, abi_ver_minor_off);

NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionHostProfile) == 20u, host_prof_size_20);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionHostProfile) == 4u, host_prof_align_4);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE == sizeof(NovaExtensionHostProfile), host_prof_req_eq);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHostProfile, struct_size) == 0u, host_prof_sz_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHostProfile, host_abi) == 4u, host_prof_abi_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHostProfile, host_capabilities) == 12u, host_prof_caps_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHostProfile, optional_features) == 16u, host_prof_opt_off);

NOVA_C99_STATIC_ASSERT(sizeof(NovaPluginContract) == 28u, contract_size_28);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaPluginContract) == 4u, contract_align_4);
NOVA_C99_STATIC_ASSERT(NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE == sizeof(NovaPluginContract), contract_req_eq);
NOVA_C99_STATIC_ASSERT(offsetof(NovaPluginContract, struct_size) == 0u, contract_sz_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaPluginContract, min_host_abi) == 4u, contract_min_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaPluginContract, max_host_abi) == 12u, contract_max_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaPluginContract, required_capabilities) == 20u, contract_caps_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaPluginContract, optional_features) == 24u, contract_opt_off);

NOVA_C99_STATIC_ASSERT(sizeof(NovaNegotiationResult) == 276u, neg_result_size_276);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaNegotiationResult) == 4u, neg_result_align_4);
NOVA_C99_STATIC_ASSERT(offsetof(NovaNegotiationResult, status) == 0u, neg_result_status_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaNegotiationResult, negotiated_abi) == 4u, neg_result_abi_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaNegotiationResult, missing_capabilities) == 12u, neg_result_missing_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaNegotiationResult, negotiated_optional_features) == 16u, neg_result_opt_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaNegotiationResult, diagnostic) == 20u, neg_result_diag_off);

NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionIdentity) == 80u, identity_size_80);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionIdentity) == 4u, identity_align_4);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionIdentity, major) == 0u, identity_major_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionIdentity, minor) == 4u, identity_minor_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionIdentity, schema_version) == 8u, identity_schema_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionIdentity, sha256) == 12u, identity_sha256_off);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_IDENTITY_SHA256_LENGTH == 64u && NOVA_EXT_IDENTITY_SHA256_CAPACITY == 65u,
                       identity_sha256_consts);

NOVA_C99_STATIC_ASSERT(offsetof(NovaPluginDescriptor, struct_size) == 0u, plugin_desc_sz_off);
NOVA_C99_STATIC_ASSERT(NOVA_PLUGIN_DESCRIPTOR_REQUIRED_SIZE <= sizeof(NovaPluginDescriptor),
                       plugin_desc_req_le_sz);
NOVA_C99_STATIC_ASSERT(offsetof(NovaUpgradeRequest, struct_size) == 0u, upgrade_req_sz_off);
NOVA_C99_STATIC_ASSERT(NOVA_UPGRADE_REQUEST_REQUIRED_SIZE <= sizeof(NovaUpgradeRequest), upgrade_req_le_sz);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionToken) == 24u, token_size_24);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionToken) == 8u, token_align_8);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionToken, magic) == 0u, token_magic_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionToken, host) == 8u, token_host_off);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionToken, generation) == 16u, token_generation_off);

/* ---- Enum / status / capability / phase constant invariants ------------- */
NOVA_C99_STATIC_ASSERT(NOVA_EXT_ABI_MAJOR == 1u && NOVA_EXT_ABI_MINOR == 0u, abi_v10_consts);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_ABI_CURRENT_PACKED == NOVA_EXT_ABI_PACK_VERSION(1u, 0u), abi_pack_current);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_ABI_PACK_VERSION(1u, 0u) < NOVA_EXT_ABI_PACK_VERSION(1u, 1u) &&
                       NOVA_EXT_ABI_PACK_VERSION(1u, 1u) < NOVA_EXT_ABI_PACK_VERSION(1u, 2u) &&
                       NOVA_EXT_ABI_PACK_VERSION(1u, 2u) < NOVA_EXT_ABI_PACK_VERSION(2u, 0u),
                       abi_pack_monotonic);

NOVA_C99_STATIC_ASSERT(NOVA_EXT_STATUS_MIN == 0 && NOVA_EXT_OK == 0, status_ok_zero);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_ERR_INVALID_ARGUMENT == 1 && NOVA_EXT_ERR_NOT_FOUND == 2 &&
                       NOVA_EXT_ERR_ALREADY_EXISTS == 3 && NOVA_EXT_ERR_OUT_OF_CAPACITY == 4 &&
                       NOVA_EXT_ERR_INVALID_STATE == 5 && NOVA_EXT_ERR_ABI_MISMATCH == 6 &&
                       NOVA_EXT_ERR_MISSING_SYMBOL == 7 && NOVA_EXT_ERR_CROSS_DOMAIN == 8 &&
                       NOVA_EXT_ERR_BUFFER_TOO_SMALL == 9 && NOVA_EXT_ERR_INVALID_ENCODING == 10 &&
                       NOVA_EXT_ERR_INVALID_TOKEN == 11 && NOVA_EXT_ERR_SHORT_STRUCT == 12 &&
                       NOVA_EXT_ERR_OUT_OF_MEMORY == 13 && NOVA_EXT_ERR_ABI_MAJOR_MISMATCH == 14 &&
                       NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED == 15 && NOVA_EXT_ERR_CAPABILITY_MISSING == 16 &&
                       NOVA_EXT_ERR_DEPENDENCY_MISSING == 17 && NOVA_EXT_ERR_DEPENDENCY_CYCLE == 18 &&
                       NOVA_EXT_ERR_DEPENDENCY_IN_USE == 19 && NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED == 20 &&
                       NOVA_EXT_ERR_UPGRADE_IMPORT_FAILED == 21 && NOVA_EXT_ERR_UPGRADE_ROLLBACK_FAILED == 22 &&
                       NOVA_EXT_STATUS_MAX == 22,
                       status_codes_exact_0_to_22);

NOVA_C99_STATIC_ASSERT(NOVA_IS_POW2_U32(NOVA_HOST_CAP_LANGUAGE_REGISTRY) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_VALUE_API) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_DOMAIN_ALLOC) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_DEBUG_TRACE) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_STATE_MIGRATION) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_HOT_RELOAD) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_TELEMETRY) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_ASYNC_FENCE) &&
                       NOVA_IS_POW2_U32(NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE),
                       host_caps_pow2);
NOVA_C99_STATIC_ASSERT((NOVA_HOST_CAP_LANGUAGE_REGISTRY + NOVA_HOST_CAP_VALUE_API +
                        NOVA_HOST_CAP_DOMAIN_ALLOC + NOVA_HOST_CAP_DEBUG_TRACE +
                        NOVA_HOST_CAP_STATE_MIGRATION + NOVA_HOST_CAP_HOT_RELOAD +
                        NOVA_HOST_CAP_TELEMETRY + NOVA_HOST_CAP_ASYNC_FENCE +
                        NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE) == NOVA_HOST_CAP_KNOWN_MASK &&
                       NOVA_HOST_CAP_KNOWN_MASK == 0x1FFu,
                       host_caps_disjoint);
NOVA_C99_STATIC_ASSERT((NOVA_HOST_CAP_DEFAULT_MASK & ~NOVA_HOST_CAP_KNOWN_MASK) == 0u,
                       host_cap_default_subset);

NOVA_C99_STATIC_ASSERT(NOVA_IS_POW2_U32(NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT) &&
                       NOVA_IS_POW2_U32(NOVA_EXT_OPT_FEAT_INCREMENTAL_IMPORT) &&
                       NOVA_IS_POW2_U32(NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS) &&
                       NOVA_IS_POW2_U32(NOVA_EXT_OPT_FEAT_STRICT_SANDBOX) &&
                       (NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT + NOVA_EXT_OPT_FEAT_INCREMENTAL_IMPORT +
                        NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS + NOVA_EXT_OPT_FEAT_STRICT_SANDBOX) ==
                           NOVA_EXT_OPT_FEAT_KNOWN_MASK &&
                       NOVA_EXT_OPT_FEAT_KNOWN_MASK == 0xFu,
                       opt_feats_disjoint);

NOVA_C99_STATIC_ASSERT(NOVA_IS_POW2_U32(NOVA_LANG_CAP_COMPILE_SOURCE) &&
                       NOVA_IS_POW2_U32(NOVA_LANG_CAP_STATIC_TYPING) &&
                       NOVA_IS_POW2_U32(NOVA_LANG_CAP_HOT_RELOAD) &&
                       NOVA_IS_POW2_U32(NOVA_LANG_CAP_STATE_MIGRATION) &&
                       NOVA_IS_POW2_U32(NOVA_LANG_CAP_MULTITHREADED) &&
                       NOVA_IS_POW2_U32(NOVA_LANG_CAP_DEBUG_TRACE) &&
                       (NOVA_LANG_CAP_COMPILE_SOURCE + NOVA_LANG_CAP_STATIC_TYPING +
                        NOVA_LANG_CAP_HOT_RELOAD + NOVA_LANG_CAP_STATE_MIGRATION +
                        NOVA_LANG_CAP_MULTITHREADED + NOVA_LANG_CAP_DEBUG_TRACE) ==
                           NOVA_LANG_CAP_KNOWN_MASK &&
                       NOVA_LANG_CAP_KNOWN_MASK == 0x3Fu,
                       lang_caps_disjoint);
NOVA_C99_STATIC_ASSERT(((NOVA_LANG_CAP_V11_TELEMETRY | NOVA_LANG_CAP_V12_ASYNC_FENCE) &
                        NOVA_LANG_CAP_KNOWN_MASK) == 0u,
                       lang_cap_v1x_no_collision);

NOVA_C99_STATIC_ASSERT(NOVA_VALUE_KIND_NIL == 0u && NOVA_VALUE_KIND_BOOL == 1u &&
                       NOVA_VALUE_KIND_INT64 == 2u && NOVA_VALUE_KIND_FLOAT64 == 3u &&
                       NOVA_VALUE_KIND_STRING == 4u && NOVA_VALUE_KIND_MAX == 4u,
                       value_kinds_exact);

NOVA_C99_STATIC_ASSERT(NOVA_UPGRADE_PHASE_IDLE == 0u && NOVA_UPGRADE_PHASE_PREPARED == 1u &&
                       NOVA_UPGRADE_PHASE_EXPORTED == 2u && NOVA_UPGRADE_PHASE_STAGED == 3u &&
                       NOVA_UPGRADE_PHASE_COMMITTED == 4u && NOVA_UPGRADE_PHASE_ROLLED_BACK == 5u &&
                       NOVA_UPGRADE_PHASE_MAX == 5u,
                       upgrade_phases_exact);

/* Exact frozen byte sizes and offsets per pointer width (x64 vs wasm32). */
#if UINTPTR_MAX == UINT64_MAX
NOVA_C99_STATIC_ASSERT(sizeof(void*) == 8u, ptr_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, string_length) == 32u, value_strlen_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, reserved) == 36u, value_reserved_x64);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionInitInfo) == 8u, init_v10_align_x64);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionInitInfoV1_1) == 8u, init_v11_align_x64);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionInitInfoV1_2) == 8u, init_v12_align_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, struct_size) == 0u, init_sz_off_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, abi_major) == 4u, init_maj_off_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, abi_minor) == 8u, init_min_off_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, get_proc_address) == 16u, init_proc_off_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, library_token) == 24u, init_tok_off_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, host_features) == 32u, init_feat_off_x64);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, reserved0) == 36u, init_res0_off_x64);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE == 32u, init_req_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfo) == 40u, init_v10_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_1) == 48u, init_v11_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_2) == 64u, init_v12_x64);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaLanguageTableV1) == 8u, table_v10_align_x64);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaLanguageTableV1_1) == 8u, table_v11_align_x64);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaLanguageTableV1_2) == 8u, table_v12_align_x64);
NOVA_C99_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == 112u, table_req_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1) == 112u, table_v10_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_1) == 128u, table_v11_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_2) == 144u, table_v12_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageAllocation) == 32u, alloc_size_x64);
#elif UINTPTR_MAX == UINT32_MAX
NOVA_C99_STATIC_ASSERT(sizeof(void*) == 4u, ptr_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, string_length) == 28u, value_strlen_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaValue, reserved) == 32u, value_reserved_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionInitInfo) == 4u, init_v10_align_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionInitInfoV1_1) == 4u, init_v11_align_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaExtensionInitInfoV1_2) == 8u, init_v12_align_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, struct_size) == 0u, init_sz_off_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, abi_major) == 4u, init_maj_off_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, abi_minor) == 8u, init_min_off_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, get_proc_address) == 12u, init_proc_off_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, library_token) == 16u, init_tok_off_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, host_features) == 20u, init_feat_off_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, reserved0) == 24u, init_res0_off_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE == 20u, init_req_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfo) == 28u, init_v10_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_1) == 36u, init_v11_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_2) == 56u, init_v12_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaLanguageTableV1) == 4u, table_v10_align_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaLanguageTableV1_1) == 4u, table_v11_align_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_C99_ALIGNOF(NovaLanguageTableV1_2) == 8u, table_v12_align_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == 64u, table_req_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1) == 64u, table_v10_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_1) == 76u, table_v11_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_2) == 96u, table_v12_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageAllocation) == 24u, alloc_size_wasm32);
#if defined(__wasm32__)
/* The v1.0 caller provides this storage. Generation control must live outside it. */
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionToken) == 24u, token_size_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionToken, generation) == 16u, token_generation_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionHost) == 3184u, host_size_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHost, active_token) == 16u, active_token_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHost, languages) == 304u, languages_wasm32);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionHost, allocations) == 1648u, allocations_wasm32);
#endif
#endif

static int32_t noop_entry_v1x(const NovaExtensionInitInfo* info) {
    (void)info;
    return NOVA_EXT_OK;
}

static void* dummy_lang_create(void* user_data) { return user_data; }
static void dummy_lang_destroy(void* instance, void* user_data) {
    (void)instance;
    (void)user_data;
}
static int32_t dummy_lang_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                               const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    (void)instance;
    (void)user_data;
    (void)method_name;
    (void)method_len;
    (void)args;
    (void)arg_count;
    (void)out_result;
    return NOVA_EXT_OK;
}
static int32_t dummy_lang_get(void* instance, void* user_data, const char* prop, uint32_t prop_len,
                              NovaValue* out_val) {
    (void)instance;
    (void)user_data;
    (void)prop;
    (void)prop_len;
    (void)out_val;
    return NOVA_EXT_OK;
}
static int32_t dummy_lang_set(void* instance, void* user_data, const char* prop, uint32_t prop_len,
                              const NovaValue* val) {
    (void)instance;
    (void)user_data;
    (void)prop;
    (void)prop_len;
    (void)val;
    return NOVA_EXT_OK;
}
static int32_t dummy_lang_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
                                   uint32_t* out_written) {
    (void)instance;
    (void)user_data;
    (void)out_bytes;
    (void)out_capacity;
    if (out_written != NULL) {
        *out_written = 0u;
    }
    return NOVA_EXT_OK;
}
static int32_t dummy_lang_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    (void)instance;
    (void)user_data;
    (void)bytes;
    (void)byte_count;
    return NOVA_EXT_OK;
}

static uint32_t verify_abi_header_helpers(void) {
    uint32_t ok = 1u;
    NovaAbiVersion v10 = NovaAbiVersion_Make(1u, 0u);
    NovaAbiVersion v11 = NovaAbiVersion_Make(1u, 1u);
    NovaAbiVersion v12 = NovaAbiVersion_Make(1u, 2u);
    NovaAbiVersion v20 = NovaAbiVersion_Make(2u, 0u);

    if (NovaAbiVersion_Compare(v10, v10) != 0 || NovaAbiVersion_Compare(v10, v11) >= 0 ||
        NovaAbiVersion_Compare(v12, v11) <= 0 || NovaAbiVersion_Compare(v12, v20) >= 0 ||
        NovaAbiVersion_Compare(v20, v10) <= 0) {
        ok = 0u;
    }
    if (NovaAbiVersion_IsCompatible(v10, v10) != 1u || NovaAbiVersion_IsCompatible(v12, v10) != 1u ||
        NovaAbiVersion_IsCompatible(v10, v11) != 0u || NovaAbiVersion_IsCompatible(v20, v10) != 0u) {
        ok = 0u;
    }
    if (NovaAbiVersion_IsInRange(v11, v10, v12) != 1u || NovaAbiVersion_IsInRange(v10, v11, v12) != 0u ||
        NovaAbiVersion_IsInRange(v20, v10, v12) != 0u || NovaAbiVersion_IsInRange(v11, v12, v10) != 0u) {
        ok = 0u;
    }

    if (NovaExt_IsStructSizeValid(0u, NOVA_EXT_INIT_INFO_REQUIRED_SIZE) != 0u ||
        NovaExt_IsStructSizeValid((uint32_t)(NOVA_EXT_INIT_INFO_REQUIRED_SIZE - 1u),
                                  NOVA_EXT_INIT_INFO_REQUIRED_SIZE) != 0u ||
        NovaExt_IsStructSizeValid((uint32_t)NOVA_EXT_INIT_INFO_REQUIRED_SIZE,
                                  NOVA_EXT_INIT_INFO_REQUIRED_SIZE) != 1u ||
        NovaExt_ClampedPrefixSize(16u, 64u) != 16u || NovaExt_ClampedPrefixSize(96u, 64u) != 64u ||
        NovaExt_ClampedPrefixSize(0u, 64u) != 0u) {
        ok = 0u;
    }

    /* Heap-exact short init_info prefix: ASan verifies zero OOB reads in header helpers. */
    {
        NovaExtensionInitInfo full;
        uint32_t dummy_tok = 1u;
        void* short_buf;
        void* tiny_buf;

        memset(&full, 0, sizeof(full));
        full.struct_size = (uint32_t)sizeof(full);
        full.abi_major = NOVA_EXT_ABI_MAJOR;
        full.abi_minor = NOVA_EXT_ABI_MINOR;
        full.get_proc_address = nova_host_v11_get_proc;
        full.library_token = &dummy_tok;
        full.host_features = NOVA_HOST_FEAT_V11_TELEMETRY;
        full.reserved0 = 0u;

        if (NovaExtensionInitInfo_HasHostFeatures(&full) != 1u ||
            NovaExtensionInitInfo_HostFeatures(&full) != NOVA_HOST_FEAT_V11_TELEMETRY ||
            NovaExtensionInitInfo_ReservedZero(&full) != 1u ||
            NovaExtensionInitInfo_ValidatePrefix(&full, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) != NOVA_EXT_OK) {
            ok = 0u;
        }
        full.reserved0 = 1u;
        if (NovaExtensionInitInfo_ReservedZero(&full) != 0u ||
            NovaExtensionInitInfo_ValidatePrefix(&full, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
                NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        full.reserved0 = 0u;

        short_buf = malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        if (short_buf == NULL) {
            ok = 0u;
        } else {
            uint32_t req_sz = (uint32_t)NOVA_EXT_INIT_INFO_REQUIRED_SIZE;
            const NovaExtensionInitInfo* short_info = (const NovaExtensionInitInfo*)short_buf;
            memcpy(short_buf, &full, NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
            memcpy(short_buf, &req_sz, sizeof(req_sz));
            if (NovaExtensionInitInfo_HasHostFeatures(short_info) != 0u ||
                NovaExtensionInitInfo_HostFeatures(short_info) != 0u ||
                NovaExtensionInitInfo_ReservedZero(short_info) != 1u ||
                NovaExtensionInitInfo_ValidatePrefix(short_info, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
                    NOVA_EXT_OK) {
                ok = 0u;
            }
            free(short_buf);
        }

        tiny_buf = malloc(sizeof(uint32_t));
        if (tiny_buf == NULL) {
            ok = 0u;
        } else {
            uint32_t tiny_sz = (uint32_t)sizeof(uint32_t);
            const NovaExtensionInitInfo* tiny_info = (const NovaExtensionInitInfo*)tiny_buf;
            memcpy(tiny_buf, &tiny_sz, sizeof(tiny_sz));
            if (NovaExtensionInitInfo_ValidatePrefix(tiny_info, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
                NOVA_EXT_ERR_SHORT_STRUCT) {
                ok = 0u;
            }
            free(tiny_buf);
        }

        if (NovaExtensionInitInfo_HasHostFeatures(NULL) != 0u ||
            NovaExtensionInitInfo_HostFeatures(NULL) != 0u ||
            NovaExtensionInitInfo_ReservedZero(NULL) != 0u ||
            NovaExtensionInitInfo_ValidatePrefix(NULL, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
                NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
    }

    /* NovaValue well-formedness & reserved-zero checks. */
    {
        NovaValue v;
        memset(&v, 0, sizeof(v));
        v.kind = NOVA_VALUE_KIND_NIL;
        if (NovaValue_IsValidKind(NOVA_VALUE_KIND_NIL) != 1u ||
            NovaValue_IsValidKind(NOVA_VALUE_KIND_STRING) != 1u ||
            NovaValue_IsValidKind(NOVA_VALUE_KIND_MAX + 1u) != 0u ||
            NovaValue_ReservedZero(&v) != 1u || NovaValue_IsWellFormed(&v) != 1u ||
            NovaValue_ReservedZero(NULL) != 0u || NovaValue_IsWellFormed(NULL) != 0u) {
            ok = 0u;
        }
        v.reserved = 7u;
        if (NovaValue_ReservedZero(&v) != 0u || NovaValue_IsWellFormed(&v) != 0u) {
            ok = 0u;
        }
        v.reserved = 0u;
        v.kind = NOVA_VALUE_KIND_STRING;
        v.string_data = NULL;
        v.string_length = 0u;
        if (NovaValue_IsWellFormed(&v) != 1u) {
            ok = 0u;
        }
        v.string_length = 4u;
        if (NovaValue_IsWellFormed(&v) != 0u) {
            ok = 0u;
        }
        v.string_data = "nova";
        if (NovaValue_IsWellFormed(&v) != 1u) {
            ok = 0u;
        }
    }

    /* Profile / contract / language table header / reload identity & upgrade helpers. */
    {
        NovaExtensionHostProfile prof;
        NovaPluginContract contract;
        NovaLanguageTableV1 tbl;
        NovaPluginDescriptor desc;
        NovaUpgradeRequest req;
        NovaExtensionIdentity host_id;
        NovaExtensionIdentity plug_id;

        memset(&prof, 0, sizeof(prof));
        memset(&contract, 0, sizeof(contract));
        memset(&tbl, 0, sizeof(tbl));
        memset(&desc, 0, sizeof(desc));
        memset(&req, 0, sizeof(req));

        prof.struct_size = (uint32_t)sizeof(prof);
        contract.struct_size = (uint32_t)sizeof(contract);
        tbl.struct_size = (uint32_t)sizeof(tbl);
        tbl.abi_major = NOVA_EXT_ABI_MAJOR;
        tbl.abi_minor = NOVA_EXT_ABI_MINOR;
        desc.struct_size = (uint32_t)sizeof(desc);
        req.struct_size = (uint32_t)sizeof(req);

        if (NovaExtensionHostProfile_IsSizeValid(&prof) != 1u ||
            NovaExtensionHostProfile_IsSizeValid(NULL) != 0u ||
            NovaPluginContract_IsSizeValid(&contract) != 1u ||
            NovaPluginContract_IsSizeValid(NULL) != 0u ||
            NovaLanguageTableV1_ValidateHeader(&tbl, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) != NOVA_EXT_OK ||
            NovaLanguageTableV1_ValidateHeader(NULL, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
                NOVA_EXT_ERR_INVALID_ARGUMENT ||
            NovaPluginDescriptor_IsSizeValid(&desc) != 1u || NovaPluginDescriptor_IsSizeValid(NULL) != 0u ||
            NovaUpgradeRequest_IsSizeValid(&req) != 1u || NovaUpgradeRequest_IsSizeValid(NULL) != 0u ||
            NovaUpgrade_IsValidPhase(NOVA_UPGRADE_PHASE_IDLE) != 1u ||
            NovaUpgrade_IsValidPhase(NOVA_UPGRADE_PHASE_ROLLED_BACK) != 1u ||
            NovaUpgrade_IsValidPhase(NOVA_UPGRADE_PHASE_MAX + 1u) != 0u) {
            ok = 0u;
        }
        prof.struct_size = (uint32_t)(NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE - 1u);
        contract.struct_size = (uint32_t)(NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE - 1u);
        tbl.struct_size = (uint32_t)(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE - 1u);
        desc.struct_size = (uint32_t)(NOVA_PLUGIN_DESCRIPTOR_REQUIRED_SIZE - 1u);
        req.struct_size = (uint32_t)(NOVA_UPGRADE_REQUEST_REQUIRED_SIZE - 1u);
        if (NovaExtensionHostProfile_IsSizeValid(&prof) != 0u ||
            NovaPluginContract_IsSizeValid(&contract) != 0u ||
            NovaLanguageTableV1_ValidateHeader(&tbl, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
                NOVA_EXT_ERR_SHORT_STRUCT ||
            NovaPluginDescriptor_IsSizeValid(&desc) != 0u || NovaUpgradeRequest_IsSizeValid(&req) != 0u) {
            ok = 0u;
        }
        tbl.struct_size = (uint32_t)sizeof(tbl);
        tbl.abi_minor = 1u;
        if (NovaLanguageTableV1_ValidateHeader(&tbl, NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR) !=
            NOVA_EXT_ERR_ABI_MISMATCH) {
            ok = 0u;
        }

        memset(&host_id, 0, sizeof(host_id));
        host_id.major = 1u;
        host_id.minor = 2u;
        host_id.schema_version = 1u;
        memcpy(host_id.sha256,
               "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
               NOVA_EXT_IDENTITY_SHA256_CAPACITY);
        plug_id = host_id;
        plug_id.minor = 1u;
        if (NovaExtensionIdentity_HasValidSha256(&host_id) != 1u ||
            NovaExtensionIdentity_IsCompatible(&host_id, &plug_id) != 1u) {
            ok = 0u;
        }
        /* Reject ahead plugin minor, major mismatch, schema mismatch, uppercase hex, and non-NUL tail. */
        plug_id.minor = 3u;
        if (NovaExtensionIdentity_IsCompatible(&host_id, &plug_id) != 0u) {
            ok = 0u;
        }
        plug_id = host_id;
        plug_id.major = 2u;
        if (NovaExtensionIdentity_IsCompatible(&host_id, &plug_id) != 0u) {
            ok = 0u;
        }
        plug_id = host_id;
        plug_id.schema_version = 2u;
        if (NovaExtensionIdentity_IsCompatible(&host_id, &plug_id) != 0u) {
            ok = 0u;
        }
        plug_id = host_id;
        plug_id.sha256[0] = 'A';
        if (NovaExtensionIdentity_HasValidSha256(&plug_id) != 0u ||
            NovaExtensionIdentity_IsCompatible(&host_id, &plug_id) != 0u) {
            ok = 0u;
        }
        plug_id = host_id;
        plug_id.sha256[NOVA_EXT_IDENTITY_SHA256_LENGTH] = 'x';
        if (NovaExtensionIdentity_HasValidSha256(&plug_id) != 0u ||
            NovaExtensionIdentity_IsCompatible(&host_id, &plug_id) != 0u) {
            ok = 0u;
        }
    }

    return ok;
}

static uint32_t verify_host_v1x_handshake_boundaries(void) {
    uint32_t ok = 1u;
    NovaCompatHostV1X* host = (NovaCompatHostV1X*)calloc(1u, sizeof(NovaCompatHostV1X));
    NovaCompatTokenV1X tok;
    NovaExtensionInitInfoV1_1 info11;
    NovaExtensionInitInfoV1_2 info12;
    NovaLanguageTableV1_2 tbl;
    NovaValueCloneFn clone_fn;
    uint32_t epoch = 0u;

    if (host == NULL) {
        return 0u;
    }

    /* 1. v1.0 host rejects v1.1 telemetry proc; table capacity matches v1.0. */
    NovaCompatHostV1X_Init(host, NOVA_EXT_ABI_MINOR_V1_0);
    if (host->table_capacity_bytes != (uint32_t)sizeof(NovaLanguageTableV1) ||
        NovaCompatHostV1X_IssueToken(host, &tok) != &tok) {
        ok = 0u;
    }
    if (nova_v1x_telemetry_mark_v1_1(&tok, 1u, 10) != NOVA_EXT_ERR_ABI_MISMATCH) {
        ok = 0u;
    }

    /* 2. v1.1 host handshake boundary checks. */
    NovaCompatHostV1X_Init(host, NOVA_EXT_ABI_MINOR_V1_1);
    if (host->table_capacity_bytes != (uint32_t)sizeof(NovaLanguageTableV1_1) ||
        NovaCompatHostV1X_IssueToken(host, &tok) != &tok) {
        ok = 0u;
    }
    NovaCompatHostV1X_FillInitInfoV1_1(host, &tok, &info11);

    if (NovaCompatHostV1X_InvokeEntry(NULL, (const NovaExtensionInitInfo*)&info11, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT ||
        NovaCompatHostV1X_InvokeEntry(host, NULL, noop_entry_v1x) != NOVA_EXT_ERR_INVALID_ARGUMENT ||
        NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&info11, NULL) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
        ok = 0u;
    }

    /* Heap-exact short init_info: REQUIRED_SIZE-1 rejected, exact REQUIRED_SIZE with minor=0 accepted. */
    {
        size_t almost_sz = NOVA_EXT_INIT_INFO_REQUIRED_SIZE - 1u;
        void* almost_buf = malloc(almost_sz);
        void* exact_buf = malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        if (almost_buf == NULL || exact_buf == NULL) {
            ok = 0u;
        } else {
            uint32_t almost_u32 = (uint32_t)almost_sz;
            uint32_t exact_u32 = (uint32_t)NOVA_EXT_INIT_INFO_REQUIRED_SIZE;
            NovaExtensionInitInfoV1_1 v10_info = info11;
            v10_info.abi_minor = NOVA_EXT_ABI_MINOR_V1_0;
            memcpy(almost_buf, &v10_info, almost_sz);
            memcpy(almost_buf, &almost_u32, sizeof(almost_u32));
            if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)almost_buf, noop_entry_v1x) !=
                NOVA_EXT_ERR_SHORT_STRUCT) {
                ok = 0u;
            }
            memcpy(exact_buf, &v10_info, NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
            memcpy(exact_buf, &exact_u32, sizeof(exact_u32));
            if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)exact_buf, noop_entry_v1x) !=
                NOVA_EXT_OK) {
                ok = 0u;
            }
        }
        free(almost_buf);
        free(exact_buf);
    }

    /* Major mismatch, ahead minor, minor-vs-size mismatch, null proc, null token, non-zero reserved. */
    {
        NovaExtensionInitInfoV1_1 bad = info11;
        bad.abi_major = 2u;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_ABI_MISMATCH) {
            ok = 0u;
        }
        bad = info11;
        bad.abi_minor = NOVA_EXT_ABI_MINOR_V1_2;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_ABI_MISMATCH) {
            ok = 0u;
        }
        bad = info11;
        bad.struct_size = (uint32_t)sizeof(NovaExtensionInitInfo);
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_SHORT_STRUCT) {
            ok = 0u;
        }
        bad = info11;
        bad.get_proc_address = NULL;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        bad = info11;
        bad.library_token = NULL;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_TOKEN) {
            ok = 0u;
        }
        bad = info11;
        bad.reserved0 = 1u;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        bad = info11;
        bad.reserved_v11 = 1u;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
    }

    if (nova_v1x_async_fence_v1_2(&tok, 1u, &epoch) != NOVA_EXT_ERR_ABI_MISMATCH) {
        ok = 0u;
    }

    /* 3. v1.2 host handshake, table registration, and value clone boundaries. */
    NovaCompatHostV1X_Init(host, NOVA_EXT_ABI_MINOR_V1_2);
    if (host->table_capacity_bytes != (uint32_t)sizeof(NovaLanguageTableV1_2) ||
        NovaCompatHostV1X_IssueToken(host, &tok) != &tok) {
        ok = 0u;
    }
    NovaCompatHostV1X_FillInitInfoV1_2(host, &tok, &info12);

    {
        NovaExtensionInitInfoV1_2 bad12 = info12;
        bad12.struct_size = (uint32_t)sizeof(NovaExtensionInitInfoV1_1);
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad12, noop_entry_v1x) !=
            NOVA_EXT_ERR_SHORT_STRUCT) {
            ok = 0u;
        }
        bad12 = info12;
        bad12.reserved_v12_a = 1u;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad12, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        bad12 = info12;
        bad12.reserved_v12_b = 1u;
        if (NovaCompatHostV1X_InvokeEntry(host, (const NovaExtensionInitInfo*)&bad12, noop_entry_v1x) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
    }

    if (nova_v1x_async_fence_v1_2(&tok, 2u, NULL) != NOVA_EXT_ERR_INVALID_ARGUMENT) {
        ok = 0u;
    }

    /* Language table v1.x boundary rejections: embedded NUL, minor-vs-size, non-zero reserved_v11. */
    memset(&tbl, 0, sizeof(tbl));
    tbl.struct_size = (uint32_t)sizeof(NovaLanguageTableV1_2);
    tbl.abi_major = NOVA_EXT_ABI_MAJOR;
    tbl.abi_minor = NOVA_EXT_ABI_MINOR_V1_2;
    tbl.language_name = "ok-lang";
    tbl.language_name_len = 7u;
    tbl.extension = "ok";
    tbl.extension_len = 2u;
    tbl.create = dummy_lang_create;
    tbl.destroy = dummy_lang_destroy;
    tbl.call = dummy_lang_call;
    tbl.get = dummy_lang_get;
    tbl.set = dummy_lang_set;
    tbl.snapshot = dummy_lang_snapshot;
    tbl.restore = dummy_lang_restore;

    {
        NovaLanguageTableV1_2 bad_tbl = tbl;
        bad_tbl.struct_size = (uint32_t)sizeof(NovaLanguageTableV1_1);
        if (nova_v1x_language_register_v1(&tok, (const NovaLanguageTableV1*)&bad_tbl) !=
            NOVA_EXT_ERR_SHORT_STRUCT) {
            ok = 0u;
        }
        bad_tbl = tbl;
        bad_tbl.abi_minor = NOVA_EXT_ABI_MINOR_V1_1;
        bad_tbl.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
        if (nova_v1x_language_register_v1(&tok, (const NovaLanguageTableV1*)&bad_tbl) !=
            NOVA_EXT_ERR_SHORT_STRUCT) {
            ok = 0u;
        }
        bad_tbl = tbl;
        bad_tbl.reserved_v11 = 1u;
        if (nova_v1x_language_register_v1(&tok, (const NovaLanguageTableV1*)&bad_tbl) !=
            NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        bad_tbl = tbl;
        bad_tbl.language_name = "a\0b";
        bad_tbl.language_name_len = 3u;
        if (nova_v1x_language_register_v1(&tok, (const NovaLanguageTableV1*)&bad_tbl) !=
            NOVA_EXT_ERR_INVALID_ENCODING) {
            ok = 0u;
        }
        bad_tbl = tbl;
        bad_tbl.extension = "x\0y";
        bad_tbl.extension_len = 3u;
        if (nova_v1x_language_register_v1(&tok, (const NovaLanguageTableV1*)&bad_tbl) !=
            NOVA_EXT_ERR_INVALID_ENCODING) {
            ok = 0u;
        }
        if (host->registered_count != 0u) {
            ok = 0u;
        }
    }

    /* Value clone validation via resolved host proc. */
    clone_fn = (NovaValueCloneFn)nova_host_v12_get_proc("nova_value_clone_v1");
    if (clone_fn == NULL) {
        ok = 0u;
    } else {
        NovaValue src;
        NovaValue dst;
        memset(&src, 0, sizeof(src));
        memset(&dst, 0, sizeof(dst));
        src.kind = NOVA_VALUE_KIND_STRING;
        src.string_data = NULL;
        src.string_length = 3u;
        if (clone_fn(&tok, &dst, &src) != NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        src.string_data = "abc";
        src.reserved = 1u;
        if (clone_fn(&tok, &dst, &src) != NOVA_EXT_ERR_INVALID_ARGUMENT) {
            ok = 0u;
        }
        src.reserved = 0u;
        if (clone_fn(&tok, &dst, &src) != NOVA_EXT_OK || dst.string_length != 3u) {
            ok = 0u;
        }
    }

    NovaCompatHostV1X_RevokeToken(host, &tok);
    if (tok.host != NULL || tok.magic != 0u || tok.generation != 0u) {
        ok = 0u;
    }
    free(host);
    return ok;
}

int32_t nova_abi_compat_verify_c99_layout(NovaAbiLayoutReport* out_report) {
    uint32_t passed = 0u;
    uint32_t helpers_ok;
    uint32_t handshake_ok;
    if (out_report == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memset(out_report, 0, sizeof(*out_report));

    {
        size_t o_i10_sz = offsetof(NovaExtensionInitInfo, struct_size);
        size_t o_i11_sz = offsetof(NovaExtensionInitInfoV1_1, struct_size);
        size_t o_i12_sz = offsetof(NovaExtensionInitInfoV1_2, struct_size);
        size_t o_i10_tok = offsetof(NovaExtensionInitInfo, library_token);
        size_t o_i11_tok = offsetof(NovaExtensionInitInfoV1_1, library_token);
        size_t o_i12_tok = offsetof(NovaExtensionInitInfoV1_2, library_token);
        size_t o_t10_sz = offsetof(NovaLanguageTableV1, struct_size);
        size_t o_t11_sz = offsetof(NovaLanguageTableV1_1, struct_size);
        size_t o_t12_sz = offsetof(NovaLanguageTableV1_2, struct_size);
        size_t o_t10_res = offsetof(NovaLanguageTableV1, restore);
        size_t o_t11_res = offsetof(NovaLanguageTableV1_1, restore);
        size_t o_t12_res = offsetof(NovaLanguageTableV1_2, restore);
        size_t o_t11_hr = offsetof(NovaLanguageTableV1_1, on_hot_reload);
        size_t o_t12_hr = offsetof(NovaLanguageTableV1_2, on_hot_reload);
        size_t s_t10 = sizeof(NovaLanguageTableV1);
        size_t s_t11 = sizeof(NovaLanguageTableV1_1);
        size_t s_t12 = sizeof(NovaLanguageTableV1_2);

        if (o_i10_sz == 0u && o_i11_sz == 0u && o_i12_sz == 0u) {
            passed += 1u;
        }
        if (o_i10_tok == o_i11_tok && o_i10_tok == o_i12_tok) {
            passed += 1u;
        }
        if (o_t10_sz == 0u && o_t11_sz == 0u && o_t12_sz == 0u) {
            passed += 1u;
        }
        if (o_t10_res == o_t11_res && o_t10_res == o_t12_res) {
            passed += 1u;
        }
        if (o_t11_hr == o_t12_hr) {
            passed += 1u;
        }
        if (s_t10 < s_t11 && s_t11 < s_t12) {
            passed += 1u;
        }
    }

    helpers_ok = verify_abi_header_helpers();
    handshake_ok = verify_host_v1x_handshake_boundaries();

    out_report->pointer_size = (uint32_t)sizeof(void*);
    out_report->init_required = (uint32_t)NOVA_EXT_INIT_INFO_REQUIRED_SIZE;
    out_report->init_v10_size = (uint32_t)sizeof(NovaExtensionInitInfo);
    out_report->init_v11_size = (uint32_t)sizeof(NovaExtensionInitInfoV1_1);
    out_report->init_v12_size = (uint32_t)sizeof(NovaExtensionInitInfoV1_2);
    out_report->table_required = (uint32_t)NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE;
    out_report->table_v10_size = (uint32_t)sizeof(NovaLanguageTableV1);
    out_report->table_v11_size = (uint32_t)sizeof(NovaLanguageTableV1_1);
    out_report->table_v12_size = (uint32_t)sizeof(NovaLanguageTableV1_2);
    out_report->checks_passed = passed;
    return (passed == 6u && helpers_ok != 0u && handshake_ok != 0u) ? NOVA_EXT_OK : NOVA_EXT_ERR_INVALID_STATE;
}
