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
