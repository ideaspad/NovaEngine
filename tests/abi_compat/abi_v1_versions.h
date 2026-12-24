#ifndef NOVA_ABI_COMPAT_V1_VERSIONS_H
#define NOVA_ABI_COMPAT_V1_VERSIONS_H

#include "nova_extension_api.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Cross-minor C99 ABI evolution definitions (v1.0 -> v1.1 -> v1.2).
 * Every minor bump strictly appends trailing fields after the frozen prefix
 * and introduces optional host procs discoverable via get_proc_address. */

#define NOVA_EXT_ABI_MINOR_V1_0 0u
#define NOVA_EXT_ABI_MINOR_V1_1 1u
#define NOVA_EXT_ABI_MINOR_V1_2 2u

/* Additional capability bits introduced in v1.1 and v1.2. */
#define NOVA_LANG_CAP_V11_TELEMETRY (1u << 6)
#define NOVA_LANG_CAP_V12_ASYNC_FENCE (1u << 7)

/* Host feature flags advertised via init_info.host_features. */
#define NOVA_HOST_FEAT_V11_TELEMETRY (1u << 0)
#define NOVA_HOST_FEAT_V12_ASYNC_FENCE (1u << 1)

/* Optional host procs added in v1.1 and v1.2. Each proc has one exact C99
 * prototype for wasm32 indirect call signature safety. */
typedef int32_t (*NovaTelemetryMarkV11Fn)(void* library_token, uint32_t tag, int64_t value);
typedef int32_t (*NovaAsyncFenceV12Fn)(void* library_token, uint64_t fence_id, uint32_t* out_epoch);

/* Optional language table callbacks appended in v1.1 and v1.2. */
typedef int32_t (*NovaLanguageHotReloadHookV11Fn)(void* instance, void* user_data, uint32_t generation,
                                                  int64_t* out_delta);
typedef int32_t (*NovaLanguageMemoryStatsV12Fn)(void* instance, void* user_data, uint64_t* out_live_bytes);

/* v1.1 InitInfo: frozen v1.0 prefix + trailing v1.1 fields. */
typedef struct NovaExtensionInitInfoV1_1 {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    NovaGetProcAddressFn get_proc_address;
    void* library_token;
    uint32_t host_features;
    uint32_t reserved0;
    /* v1.1 trailing fields */
    uint32_t host_v11_flags;
    uint32_t reserved_v11;
} NovaExtensionInitInfoV1_1;

/* v1.2 InitInfo: frozen v1.1 prefix + trailing v1.2 fields. */
typedef struct NovaExtensionInitInfoV1_2 {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    NovaGetProcAddressFn get_proc_address;
    void* library_token;
    uint32_t host_features;
    uint32_t reserved0;
    /* v1.1 trailing fields */
    uint32_t host_v11_flags;
    uint32_t reserved_v11;
    /* v1.2 trailing fields */
    uint64_t session_epoch;
    uint32_t reserved_v12_a;
    uint32_t reserved_v12_b;
} NovaExtensionInitInfoV1_2;

/* v1.1 LanguageTable: frozen v1.0 prefix + trailing v1.1 fields. */
typedef struct NovaLanguageTableV1_1 {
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
    /* v1.1 trailing fields */
    uint32_t hot_reload_protocol;
    uint32_t reserved_v11;
    NovaLanguageHotReloadHookV11Fn on_hot_reload;
} NovaLanguageTableV1_1;

/* v1.2 LanguageTable: frozen v1.1 prefix + trailing v1.2 fields. */
typedef struct NovaLanguageTableV1_2 {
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
    /* v1.1 trailing fields */
    uint32_t hot_reload_protocol;
    uint32_t reserved_v11;
    NovaLanguageHotReloadHookV11Fn on_hot_reload;
    /* v1.2 trailing fields */
    uint64_t memory_budget_bytes;
    NovaLanguageMemoryStatsV12Fn memory_stats;
} NovaLanguageTableV1_2;

/* Required byte sizes through the final declared field of each minor revision. */
#define NOVA_EXT_INIT_INFO_V1_1_REQUIRED_SIZE NOVA_EXT_FIELD_END_OFFSET(NovaExtensionInitInfoV1_1, reserved_v11)
#define NOVA_EXT_INIT_INFO_V1_2_REQUIRED_SIZE NOVA_EXT_FIELD_END_OFFSET(NovaExtensionInitInfoV1_2, reserved_v12_b)
#define NOVA_LANGUAGE_TABLE_V1_1_REQUIRED_SIZE NOVA_EXT_FIELD_END_OFFSET(NovaLanguageTableV1_1, on_hot_reload)
#define NOVA_LANGUAGE_TABLE_V1_2_REQUIRED_SIZE NOVA_EXT_FIELD_END_OFFSET(NovaLanguageTableV1_2, memory_stats)

/* Plugin negotiation modes used by v1.1 / v1.2 test plugins. */
#define NOVA_COMPAT_MODE_DEGRADE 0u
#define NOVA_COMPAT_MODE_DEGRADE_OVERSIZED_TABLE 1u
#define NOVA_COMPAT_MODE_STRICT_ENTRY 2u
#define NOVA_COMPAT_MODE_STRICT_TABLE_MINOR 3u

typedef struct NovaAbiLayoutReport {
    uint32_t pointer_size;
    uint32_t init_required;
    uint32_t init_v10_size;
    uint32_t init_v11_size;
    uint32_t init_v12_size;
    uint32_t table_required;
    uint32_t table_v10_size;
    uint32_t table_v11_size;
    uint32_t table_v12_size;
    uint32_t checks_passed;
} NovaAbiLayoutReport;

/* Strict ISO C99 / C++20 compile-time alignment, size, and prefix-freeze guards. */
#define NOVA_ABI_V1_JOIN2(a, b) a##b
#define NOVA_ABI_V1_JOIN(a, b) NOVA_ABI_V1_JOIN2(a, b)

#ifdef __cplusplus
#define NOVA_ABI_V1_STATIC_ASSERT(cond, label) static_assert((cond), #label)
#define NOVA_ABI_V1_ALIGNOF(type, tag) alignof(type)
#define NOVA_ABI_V1_ASSERT_ALIGN_VALID(type, tag)                                                        \
    NOVA_ABI_V1_STATIC_ASSERT(alignof(type) != 0u && ((alignof(type) & (alignof(type) - 1u)) == 0u),     \
                              NOVA_ABI_V1_JOIN(align_pow2_, tag));                                       \
    NOVA_ABI_V1_STATIC_ASSERT((sizeof(type) % alignof(type)) == 0u, NOVA_ABI_V1_JOIN(align_div_, tag));  \
    NOVA_ABI_V1_STATIC_ASSERT(sizeof(type) <= UINT32_MAX, NOVA_ABI_V1_JOIN(size_u32_, tag))
#else
#define NOVA_ABI_V1_STATIC_ASSERT(cond, label) \
    typedef char NOVA_ABI_V1_JOIN(nova_abi_v1_static_assert_, label)[(cond) ? 1 : -1]
#define NOVA_ABI_V1_ALIGNOF(type, tag) offsetof(NOVA_ABI_V1_JOIN(NovaAbiV1AlignProbe_, tag), value)
#define NOVA_ABI_V1_ASSERT_ALIGN_VALID(type, tag)                                                        \
    typedef struct NOVA_ABI_V1_JOIN(NovaAbiV1AlignProbe_, tag) {                                         \
        char pad;                                                                                        \
        type value;                                                                                      \
    } NOVA_ABI_V1_JOIN(NovaAbiV1AlignProbe_, tag);                                                       \
    NOVA_ABI_V1_STATIC_ASSERT(NOVA_ABI_V1_ALIGNOF(type, tag) != 0u &&                                    \
                              ((NOVA_ABI_V1_ALIGNOF(type, tag) & (NOVA_ABI_V1_ALIGNOF(type, tag) - 1u)) == 0u), \
                              NOVA_ABI_V1_JOIN(align_pow2_, tag));                                       \
    NOVA_ABI_V1_STATIC_ASSERT((sizeof(type) % NOVA_ABI_V1_ALIGNOF(type, tag)) == 0u,                     \
                              NOVA_ABI_V1_JOIN(align_div_, tag));                                        \
    NOVA_ABI_V1_STATIC_ASSERT(sizeof(type) <= UINT32_MAX, NOVA_ABI_V1_JOIN(size_u32_, tag))
#endif

#define NOVA_ABI_V1_ASSERT_SAME_FIELD(t1, t2, field, label)                                              \
    NOVA_ABI_V1_STATIC_ASSERT(offsetof(t1, field) == offsetof(t2, field), NOVA_ABI_V1_JOIN(off_, label)); \
    NOVA_ABI_V1_STATIC_ASSERT(NOVA_EXT_FIELD_SIZE(t1, field) == NOVA_EXT_FIELD_SIZE(t2, field),          \
                              NOVA_ABI_V1_JOIN(sz_, label))

NOVA_ABI_V1_STATIC_ASSERT(NOVA_EXT_ABI_MINOR_V1_0 == 0u && NOVA_EXT_ABI_MINOR_V1_1 == 1u &&
                          NOVA_EXT_ABI_MINOR_V1_2 == 2u,
                          minor_constants);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_LANG_CAP_V11_TELEMETRY != 0u && NOVA_LANG_CAP_V12_ASYNC_FENCE != 0u &&
                          (NOVA_LANG_CAP_V11_TELEMETRY & NOVA_LANG_CAP_V12_ASYNC_FENCE) == 0u &&
                          ((NOVA_LANG_CAP_V11_TELEMETRY | NOVA_LANG_CAP_V12_ASYNC_FENCE) &
                           NOVA_LANG_CAP_KNOWN_MASK) == 0u,
                          lang_cap_v1x_bits);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_HOST_FEAT_V11_TELEMETRY != 0u && NOVA_HOST_FEAT_V12_ASYNC_FENCE != 0u &&
                          (NOVA_HOST_FEAT_V11_TELEMETRY & NOVA_HOST_FEAT_V12_ASYNC_FENCE) == 0u,
                          host_feat_v1x_bits);

NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaExtensionInitInfo, InitInfoV1_0);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaExtensionInitInfoV1_1, InitInfoV1_1);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaExtensionInitInfoV1_2, InitInfoV1_2);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaLanguageTableV1, LanguageTableV1_0);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaLanguageTableV1_1, LanguageTableV1_1);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaLanguageTableV1_2, LanguageTableV1_2);
NOVA_ABI_V1_ASSERT_ALIGN_VALID(NovaAbiLayoutReport, AbiLayoutReport);

NOVA_ABI_V1_STATIC_ASSERT(NOVA_ABI_V1_ALIGNOF(NovaExtensionInitInfoV1_1, InitInfoV1_1) >=
                          NOVA_ABI_V1_ALIGNOF(NovaExtensionInitInfo, InitInfoV1_0),
                          init_align_mono_v11);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_ABI_V1_ALIGNOF(NovaExtensionInitInfoV1_2, InitInfoV1_2) >=
                          NOVA_ABI_V1_ALIGNOF(NovaExtensionInitInfoV1_1, InitInfoV1_1),
                          init_align_mono_v12);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_ABI_V1_ALIGNOF(NovaLanguageTableV1_1, LanguageTableV1_1) >=
                          NOVA_ABI_V1_ALIGNOF(NovaLanguageTableV1, LanguageTableV1_0),
                          table_align_mono_v11);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_ABI_V1_ALIGNOF(NovaLanguageTableV1_2, LanguageTableV1_2) >=
                          NOVA_ABI_V1_ALIGNOF(NovaLanguageTableV1_1, LanguageTableV1_1),
                          table_align_mono_v12);

NOVA_ABI_V1_STATIC_ASSERT(offsetof(NovaExtensionInitInfo, struct_size) == 0u &&
                          offsetof(NovaExtensionInitInfoV1_1, struct_size) == 0u &&
                          offsetof(NovaExtensionInitInfoV1_2, struct_size) == 0u &&
                          offsetof(NovaLanguageTableV1, struct_size) == 0u &&
                          offsetof(NovaLanguageTableV1_1, struct_size) == 0u &&
                          offsetof(NovaLanguageTableV1_2, struct_size) == 0u,
                          struct_size_at_offset_zero);

NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, struct_size, h_i11_sz);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, abi_major, h_i11_maj);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, abi_minor, h_i11_min);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, get_proc_address, h_i11_proc);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, library_token, h_i11_tok);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, host_features, h_i11_feat);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfo, NovaExtensionInitInfoV1_1, reserved0, h_i11_res0);

NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, struct_size, h_i12_sz);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, abi_major, h_i12_maj);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, abi_minor, h_i12_min);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, get_proc_address, h_i12_proc);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, library_token, h_i12_tok);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, host_features, h_i12_feat);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, reserved0, h_i12_res0);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, host_v11_flags, h_i12_v11f);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaExtensionInitInfoV1_1, NovaExtensionInitInfoV1_2, reserved_v11, h_i12_v11r);

NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, struct_size, h_t11_sz);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, abi_major, h_t11_maj);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, abi_minor, h_t11_min);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, capabilities, h_t11_caps);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, language_name, h_t11_name);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, language_name_len, h_t11_nlen);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, extension, h_t11_ext);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, extension_len, h_t11_elen);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, user_data, h_t11_ud);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, create, h_t11_cr);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, destroy, h_t11_ds);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, call, h_t11_ca);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, get, h_t11_gt);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, set, h_t11_st);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, snapshot, h_t11_sn);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1, NovaLanguageTableV1_1, restore, h_t11_rs);

NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, struct_size, h_t12_sz);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, abi_major, h_t12_maj);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, abi_minor, h_t12_min);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, capabilities, h_t12_caps);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, language_name, h_t12_name);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, language_name_len, h_t12_nlen);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, extension, h_t12_ext);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, extension_len, h_t12_elen);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, user_data, h_t12_ud);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, create, h_t12_cr);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, destroy, h_t12_ds);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, call, h_t12_ca);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, get, h_t12_gt);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, set, h_t12_st);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, snapshot, h_t12_sn);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, restore, h_t12_rs);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, hot_reload_protocol, h_t12_hrp);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, reserved_v11, h_t12_r11);
NOVA_ABI_V1_ASSERT_SAME_FIELD(NovaLanguageTableV1_1, NovaLanguageTableV1_2, on_hot_reload, h_t12_ohr);

NOVA_ABI_V1_STATIC_ASSERT(NOVA_EXT_INIT_INFO_REQUIRED_SIZE < sizeof(NovaExtensionInitInfo) &&
                          sizeof(NovaExtensionInitInfo) < sizeof(NovaExtensionInitInfoV1_1) &&
                          sizeof(NovaExtensionInitInfoV1_1) < sizeof(NovaExtensionInitInfoV1_2),
                          init_sizes_strictly_increasing);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_EXT_INIT_INFO_V1_1_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfoV1_1) &&
                          NOVA_EXT_INIT_INFO_V1_2_REQUIRED_SIZE <= sizeof(NovaExtensionInitInfoV1_2) &&
                          offsetof(NovaExtensionInitInfoV1_1, host_v11_flags) >= sizeof(NovaExtensionInitInfo) &&
                          offsetof(NovaExtensionInitInfoV1_2, session_epoch) >= sizeof(NovaExtensionInitInfoV1_1),
                          init_tail_non_overlapping);

NOVA_ABI_V1_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == sizeof(NovaLanguageTableV1) &&
                          sizeof(NovaLanguageTableV1) < sizeof(NovaLanguageTableV1_1) &&
                          sizeof(NovaLanguageTableV1_1) < sizeof(NovaLanguageTableV1_2),
                          table_sizes_strictly_increasing);
NOVA_ABI_V1_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_1_REQUIRED_SIZE <= sizeof(NovaLanguageTableV1_1) &&
                          NOVA_LANGUAGE_TABLE_V1_2_REQUIRED_SIZE <= sizeof(NovaLanguageTableV1_2) &&
                          offsetof(NovaLanguageTableV1_1, hot_reload_protocol) >= sizeof(NovaLanguageTableV1) &&
                          offsetof(NovaLanguageTableV1_2, memory_budget_bytes) >= sizeof(NovaLanguageTableV1_1),
                          table_tail_non_overlapping);

NOVA_ABI_V1_STATIC_ASSERT(sizeof(NovaAbiLayoutReport) == 40u &&
                          NOVA_ABI_V1_ALIGNOF(NovaAbiLayoutReport, AbiLayoutReport) == 4u,
                          layout_report_size_and_align);

#if UINTPTR_MAX == UINT64_MAX
NOVA_ABI_V1_STATIC_ASSERT(sizeof(void*) == 8u && NOVA_EXT_INIT_INFO_REQUIRED_SIZE == 32u &&
                          sizeof(NovaExtensionInitInfo) == 40u &&
                          sizeof(NovaExtensionInitInfoV1_1) == 48u &&
                          sizeof(NovaExtensionInitInfoV1_2) == 64u &&
                          NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == 112u &&
                          sizeof(NovaLanguageTableV1) == 112u &&
                          sizeof(NovaLanguageTableV1_1) == 128u &&
                          sizeof(NovaLanguageTableV1_2) == 144u,
                          frozen_sizes_ptr64);
#elif UINTPTR_MAX == UINT32_MAX
NOVA_ABI_V1_STATIC_ASSERT(sizeof(void*) == 4u && NOVA_EXT_INIT_INFO_REQUIRED_SIZE == 20u &&
                          sizeof(NovaExtensionInitInfo) == 28u &&
                          sizeof(NovaExtensionInitInfoV1_1) == 36u &&
                          sizeof(NovaExtensionInitInfoV1_2) == 56u &&
                          NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == 64u &&
                          sizeof(NovaLanguageTableV1) == 64u &&
                          sizeof(NovaLanguageTableV1_1) == 76u &&
                          sizeof(NovaLanguageTableV1_2) == 96u,
                          frozen_sizes_ptr32);
#endif

/* Layout freeze verification TU (layout_freeze_c99.c). */
int32_t nova_abi_compat_verify_c99_layout(NovaAbiLayoutReport* out_report);

/* Exact-heap v1.0 plugin TU (plugin_v10_heap.c - includes only v1.0 header). */
int32_t nova_v10_heap_plugin_entry(const NovaExtensionInitInfo* init_info);
void nova_v10_heap_plugin_release_table(void);
uint32_t nova_v10_heap_plugin_live_tables(void);

/* v1.1 plugin TU (plugin_v11_c99.c). */
void nova_v11_plugin_set_mode(uint32_t mode);
int32_t nova_v11_plugin_entry(const NovaExtensionInitInfo* init_info);
void nova_v11_plugin_release_table(void);
uint32_t nova_v11_plugin_live_tables(void);
uint32_t nova_v11_plugin_negotiated_minor(void);
uint32_t nova_v11_plugin_telemetry_calls(void);

/* v1.2 plugin TU (plugin_v12_c99.c). */
void nova_v12_plugin_set_mode(uint32_t mode);
int32_t nova_v12_plugin_entry(const NovaExtensionInitInfo* init_info);
void nova_v12_plugin_release_table(void);
uint32_t nova_v12_plugin_live_tables(void);
uint32_t nova_v12_plugin_negotiated_minor(void);
uint32_t nova_v12_plugin_telemetry_calls(void);
uint32_t nova_v12_plugin_fence_calls(void);
uint32_t nova_v12_plugin_last_fence_epoch(void);

#ifdef __cplusplus
}
#endif

#endif /* NOVA_ABI_COMPAT_V1_VERSIONS_H */
