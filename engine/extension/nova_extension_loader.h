#ifndef NOVA_EXTENSION_LOADER_H
#define NOVA_EXTENSION_LOADER_H

#include "nova_extension_api.h"
#include "nova_extension_reload.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure ISO C99 cross-platform dynamic native plugin loader (zero STL).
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

#define NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL "nova_extension_get_entry"
#define NOVA_DYNAMIC_LIBRARY_MAGIC UINT64_C(0x4E4F5641444C4942)
#define NOVA_DYNAMIC_PATH_CAPACITY 512u
#define NOVA_DYNAMIC_SYMBOL_CAPACITY 128u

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

/* Opens an OS dynamic library after validating spec and running validate_pre_load.
 * Zero-initialize out_library before first use. On failure, out_library remains
 * closed and diagnostic details are written to out_diagnostic (if non-NULL) and
 * out_library->diagnostic (if out_library is non-NULL). */
int32_t NovaDynamicPlugin_Open(const NovaDynamicPluginSpec* spec, NovaDynamicLibrary* out_library,
                               char* out_diagnostic, uint32_t diagnostic_capacity);

/* Resolves the plugin entry point (NovaExtensionEntryFn) from an open library.
 * Passing symbol_name == NULL resolves NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL. */
int32_t NovaDynamicPlugin_ResolveEntry(NovaDynamicLibrary* library, const char* symbol_name,
                                       NovaExtensionEntryFn* out_entry);

/* Resolves an arbitrary exported C function symbol from an open library. */
int32_t NovaDynamicPlugin_ResolveProc(NovaDynamicLibrary* library, const char* symbol_name,
                                      NovaProcFn* out_proc);

/* Closes an open OS dynamic library handle. On OS close failure, leaves library
 * intact and retryable. Calling on an already-closed zeroed library returns
 * NOVA_EXT_ERR_INVALID_STATE. */
int32_t NovaDynamicPlugin_Close(NovaDynamicLibrary* library);

/* Returns the last diagnostic string recorded on library, or "" if NULL. */
const char* NovaDynamicPlugin_Diagnostic(const NovaDynamicLibrary* library);

/* Opens a dynamic plugin per spec, resolves its entry symbol, and invokes it on
 * host using Wave 1's NovaExtensionHost_InvokeEntryNegotiated. On ANY failure
 * (open, validation, missing symbol, ABI/capability mismatch, or entry failure),
 * closes the OS handle immediately before returning (zero leaked OS handles). */
int32_t NovaDynamicPlugin_LoadIntoHost(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       NovaDynamicLibrary* out_library,
                                       NovaNegotiationResult* out_negotiation);

/* Opens a dynamic plugin, validates & resolves its entry, negotiates its contract
 * against host_profile, prepares initial instances in slot, drains, and publishes.
 * The slot assumes ownership of the OS library handle and closes it automatically
 * upon subsequent upgrade commit or NovaExtension_Unload. On any failure, closes
 * the OS handle immediately (zero leaked OS handles). */
int32_t NovaDynamicPlugin_LoadIntoSlot(NovaExtensionSlot* slot,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaExtensionIdentity* host_identity,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       const NovaExtensionIdentity* plugin_identity,
                                       const NovaExtensionState* initial_states,
                                       uint32_t initial_state_count, uint64_t baseline,
                                       NovaNegotiationResult* out_negotiation);

/* Upgrades an active slot to a new dynamic plugin via Wave 1's
 * NovaExtension_ExecuteUpgrade.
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
