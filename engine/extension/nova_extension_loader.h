#ifndef NOVA_EXTENSION_LOADER_H
#define NOVA_EXTENSION_LOADER_H

#include "nova_extension_api.h"
#include "nova_extension_reload.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure ISO C99 cross-platform dynamic native plugin loader (zero STL, zero platform headers).
 * - Win32: LoadLibraryW (UTF-8 -> UTF-16) / GetProcAddress / FreeLibrary
 * - POSIX (Linux / macOS / Android): dlopen(RTLD_NOW | RTLD_LOCAL) / dlsym / dlclose
 * - Emscripten/WASM & iOS static builds: fail-closed NOVA_EXT_ERR_UNSUPPORTED
 */

#ifndef NOVA_EXT_ERR_UNSUPPORTED
#define NOVA_EXT_ERR_UNSUPPORTED 23
#endif
#ifndef NOVA_EXT_ERR_LOAD_FAILED
#define NOVA_EXT_ERR_LOAD_FAILED 24
#endif
#ifndef NOVA_EXT_ERR_VALIDATION_FAILED
#define NOVA_EXT_ERR_VALIDATION_FAILED 25
#endif
#ifndef NOVA_EXT_ERR_VERSION_DOWNGRADE
#define NOVA_EXT_ERR_VERSION_DOWNGRADE 26
#endif

/* Optional NovaDynamicPluginSpec::flags bitmask (additive, default 0). */
#define NOVA_DYNAMIC_FLAG_REQUIRE_RELATIVE_PATH (1u << 0)
#define NOVA_DYNAMIC_FLAG_REQUIRE_SHA256 (1u << 1)
#define NOVA_DYNAMIC_FLAG_ALLOW_DOWNGRADE (1u << 2)

#define NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL "nova_extension_get_entry"
#define NOVA_DYNAMIC_LIBRARY_MAGIC UINT64_C(0x4E4F5641444C4942)
#define NOVA_DYNAMIC_PATH_CAPACITY 512u
#define NOVA_DYNAMIC_SYMBOL_CAPACITY 128u
#define NOVA_DYNAMIC_MAX_TRACKED_PLUGINS 64u
#define NOVA_DYNAMIC_SHA256_HEX_LENGTH 64u
#define NOVA_DYNAMIC_MAX_FILE_BYTES (64u * 1024u * 1024u)

#if defined(_WIN32) || defined(__CYGWIN__)
#define NOVA_EXTENSION_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_EXTENSION_EXPORT __attribute__((visibility("default")))
#else
#define NOVA_EXTENSION_EXPORT
#endif

/* Optional pre-load validator callback (e.g. SHA-256 digest / code signature gate).
 * Invoked BEFORE LoadLibraryW/dlopen. Returning anything other than NOVA_EXT_OK
 * aborts loading without opening the OS library. */
typedef int32_t (*NovaDynamicPluginValidateFn)(const char* library_path, uint32_t library_path_len,
                                               void* user_data, char* out_diagnostic,
                                               uint32_t diagnostic_capacity);

typedef struct NovaDynamicPluginSpec {
    uint32_t struct_size;
    const char* library_path;
    uint32_t library_path_len; /* 0 = compute via strlen(library_path) */
    const char* entry_symbol;  /* NULL or empty = NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL */
    uint32_t entry_symbol_len; /* 0 = compute via strlen(entry_symbol) when non-NULL */
    NovaDynamicPluginValidateFn validate_pre_load;
    void* validator_user_data;
    /* Optional trailing hardening fields (read only when struct_size covers each field). */
    uint32_t flags;               /* NOVA_DYNAMIC_FLAG_* bitmask */
    uint32_t reserved0;
    const char* base_dir;         /* Optional root dir; when set, library_path MUST be relative */
    uint32_t base_dir_len;        /* 0 = compute via strlen(base_dir) when non-NULL */
    uint32_t reserved1;
    const char* expected_sha256;  /* Optional 64-char hex SHA-256 verified BEFORE OS load */
    uint32_t expected_sha256_len; /* 0 = compute via strlen(expected_sha256) when non-NULL */
    uint32_t reserved2;
    const char* plugin_id;        /* Optional unique plugin ID for duplicate-load protection */
    uint32_t plugin_id_len;       /* 0 = compute via strlen(plugin_id) when non-NULL */
    NovaAbiVersion plugin_version;/* Optional semantic version for downgrade protection */
} NovaDynamicPluginSpec;

#define NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE \
    (offsetof(NovaDynamicPluginSpec, validator_user_data) + \
     sizeof(((const NovaDynamicPluginSpec*)0)->validator_user_data))

typedef struct NovaDynamicLibrary {
    uint64_t magic;
    void* os_handle;
    uint32_t owned_by_loader;
    uint32_t reserved0;
    char path[NOVA_DYNAMIC_PATH_CAPACITY];
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
} NovaDynamicLibrary;

/* Returns 1 on targets with runtime dynamic library loading (Win32, Linux, macOS,
 * Android), or 0 on static-only targets (Emscripten/WASM, iOS). */
uint32_t NovaDynamicPlugin_IsSupported(void);

/* Returns the count of currently open OS library handles tracked by this loader. */
uint32_t NovaDynamicPlugin_ActiveHandleCount(void);

/* Returns 1 if an active dynamic plugin with the given plugin_id is currently loaded, else 0. */
uint32_t NovaDynamicPlugin_IsPluginIdLoaded(const char* plugin_id, uint32_t plugin_id_len);

/* Validates a UTF-8 plugin path against traversal ('..'), UNC/device prefixes, control chars,
 * drive-relative/ADS colons, and (when require_relative != 0) absolute/drive-qualified paths.
 * Pure check; works identically on all targets including WASM/iOS. */
int32_t NovaDynamicPlugin_ValidatePath(const char* path, uint32_t path_len,
                                       uint32_t require_relative, char* out_diagnostic,
                                       uint32_t diagnostic_capacity);

/* Computes lowercase 64-char hex FIPS 180-4 SHA-256 of a regular non-empty file (<= 64 MiB).
 * Returns NOVA_EXT_ERR_UNSUPPORTED on static/WASM targets, NOVA_EXT_ERR_NOT_FOUND when missing,
 * or NOVA_EXT_ERR_VALIDATION_FAILED for unsafe path / empty / directory / oversized files. */
int32_t NovaDynamicPlugin_ComputeFileSha256(const char* path, char out_hex[65],
                                            char* out_diagnostic, uint32_t diagnostic_capacity);

/* Opens an OS dynamic library after validating spec, path safety, duplicate plugin_id,
 * optional SHA-256 digest, and validate_pre_load. Zero-initialize out_library before first use.
 * On failure, out_library remains closed and diagnostic details are written to out_diagnostic
 * (if non-NULL) and out_library->diagnostic (if out_library is non-NULL). */
int32_t NovaDynamicPlugin_Open(const NovaDynamicPluginSpec* spec, NovaDynamicLibrary* out_library,
                               char* out_diagnostic, uint32_t diagnostic_capacity);

/* Resolves the plugin entry point (NovaExtensionEntryFn) from an open library.
 * Passing symbol_name == NULL resolves NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL. */
int32_t NovaDynamicPlugin_ResolveEntry(NovaDynamicLibrary* library, const char* symbol_name,
                                       NovaExtensionEntryFn* out_entry);

/* Resolves an arbitrary exported C function symbol from an open library. */
int32_t NovaDynamicPlugin_ResolveProc(NovaDynamicLibrary* library, const char* symbol_name,
                                      NovaProcFn* out_proc);

/* Closes an open OS dynamic library handle and releases any tracked plugin_id claim.
 * On OS close failure, leaves library intact and retryable. Calling on an already-closed
 * zeroed library returns NOVA_EXT_ERR_INVALID_STATE. */
int32_t NovaDynamicPlugin_Close(NovaDynamicLibrary* library);

/* Returns the last diagnostic string recorded on library, or "" if NULL. */
const char* NovaDynamicPlugin_Diagnostic(const NovaDynamicLibrary* library);

/* Negotiates contract against host_profile BEFORE opening the OS library, then opens
 * the plugin, resolves its entry symbol, and invokes it on host via
 * NovaExtensionHost_InvokeEntryNegotiated. On ANY failure (ABI/capability mismatch,
 * path/SHA-256/validator failure, duplicate plugin_id, missing symbol, or partial entry
 * failure), closes the OS handle immediately before returning (zero leaked OS handles). */
int32_t NovaDynamicPlugin_LoadIntoHost(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       NovaDynamicLibrary* out_library,
                                       NovaNegotiationResult* out_negotiation);

/* Negotiates contract & identity BEFORE opening the OS library, validates an empty idle
 * slot, opens the dynamic plugin, resolves its entry, prepares initial instances in slot,
 * drains, and publishes. The slot assumes ownership of the OS library handle and closes it
 * automatically upon subsequent upgrade commit or NovaExtension_Unload. On any failure,
 * closes the OS handle immediately (zero leaked OS handles). */
int32_t NovaDynamicPlugin_LoadIntoSlot(NovaExtensionSlot* slot,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaExtensionIdentity* host_identity,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       const NovaExtensionIdentity* plugin_identity,
                                       const NovaExtensionState* initial_states,
                                       uint32_t initial_state_count, uint64_t baseline,
                                       NovaNegotiationResult* out_negotiation);

/* Upgrades an active slot to a new dynamic plugin via NovaExtension_ExecuteUpgrade.
 * Fails closed BEFORE opening the candidate library on contract/identity mismatch,
 * version downgrade (unless NOVA_DYNAMIC_FLAG_ALLOW_DOWNGRADE is set), duplicate
 * plugin_id active in another slot/host, or active leases blocking drain.
 * - On commit: old library handle is closed ONLY AFTER commit succeeds.
 * - On rollback or any failure: new library handle is closed immediately while
 *   the old active library handle stays open and live.
 * Zero leaked OS handles across all paths. */
int32_t NovaDynamicPlugin_UpgradeInHost(NovaExtensionSlot* slot,
                                        const NovaExtensionHostProfile* host_profile,
                                        const NovaExtensionIdentity* host_identity,
                                        const NovaPluginContract* candidate_contract,
                                        const NovaDynamicPluginSpec* candidate_spec,
                                        const NovaExtensionIdentity* candidate_identity,
                                        uint64_t baseline, NovaUpgradeExportStateFn export_state,
                                        NovaUpgradeImportStateFn import_state,
                                        void* migration_user_data, NovaUpgradeResult* out_result);

#ifdef __cplusplus
}
#endif

#endif /* NOVA_EXTENSION_LOADER_H */
