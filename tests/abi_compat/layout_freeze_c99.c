#include "abi_v1_versions.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* C99 compile-time static assertion without C11 _Static_assert. */
#define NOVA_C99_JOIN2(a, b) a##b
#define NOVA_C99_JOIN(a, b) NOVA_C99_JOIN2(a, b)
#define NOVA_C99_STATIC_ASSERT(cond, label) \
    typedef char NOVA_C99_JOIN(nova_c99_static_assert_, label)[(cond) ? 1 : -1]

#define NOVA_ASSERT_SAME_FIELD(t1, t2, field, label)                                                  \
    NOVA_C99_STATIC_ASSERT(offsetof(t1, field) == offsetof(t2, field), NOVA_C99_JOIN(off_, label));   \
    NOVA_C99_STATIC_ASSERT(sizeof(((const t1*)0)->field) == sizeof(((const t2*)0)->field),            \
                           NOVA_C99_JOIN(sz_, label))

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
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE < sizeof(NovaExtensionInitInfo), init_req_lt_v10);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfo) < sizeof(NovaExtensionInitInfoV1_1), init_v10_lt_v11);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_1) < sizeof(NovaExtensionInitInfoV1_2), init_v11_lt_v12);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfoV1_1, host_v11_flags) >= sizeof(NovaExtensionInitInfo),
                       init_v11_tail_after_v10);
NOVA_C99_STATIC_ASSERT(offsetof(NovaExtensionInitInfoV1_2, session_epoch) >= sizeof(NovaExtensionInitInfoV1_1),
                       init_v12_tail_after_v11);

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

/* Exact frozen byte sizes per pointer width (x64 vs wasm32). */
#if UINTPTR_MAX == UINT64_MAX
NOVA_C99_STATIC_ASSERT(sizeof(void*) == 8u, ptr_x64);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE == 32u, init_req_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfo) == 40u, init_v10_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_1) == 48u, init_v11_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_2) == 64u, init_v12_x64);
NOVA_C99_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == 112u, table_req_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1) == 112u, table_v10_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_1) == 128u, table_v11_x64);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_2) == 144u, table_v12_x64);
#elif UINTPTR_MAX == UINT32_MAX
NOVA_C99_STATIC_ASSERT(sizeof(void*) == 4u, ptr_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE == 20u, init_req_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfo) == 28u, init_v10_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_1) == 36u, init_v11_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaExtensionInitInfoV1_2) == 56u, init_v12_wasm32);
NOVA_C99_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == 64u, table_req_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1) == 64u, table_v10_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_1) == 76u, table_v11_wasm32);
NOVA_C99_STATIC_ASSERT(sizeof(NovaLanguageTableV1_2) == 96u, table_v12_wasm32);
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

int32_t nova_abi_compat_verify_c99_layout(NovaAbiLayoutReport* out_report) {
    uint32_t passed = 0u;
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
    return passed == 6u ? NOVA_EXT_OK : NOVA_EXT_ERR_INVALID_STATE;
}
