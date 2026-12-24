#ifndef NOVA_SUST03_PLUGINS_H
#define NOVA_SUST03_PLUGINS_H

#include <stdint.h>

#include "nova_extension_reload.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(NOVA_SUST03_BUILD_DLL)
#if defined(_WIN32)
#define NOVA_SUST03_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_SUST03_EXPORT __attribute__((visibility("default")))
#else
#define NOVA_SUST03_EXPORT
#endif
#else
#define NOVA_SUST03_EXPORT
#endif

#define NOVA_SUST03_ENTRY_SYMBOL "nova_sust03_plugin_entry"
#define NOVA_SUST03_DYN_LANG_NAME "sust03-dyn"
#define NOVA_SUST03_REC06_LANG_NAME "sust03-rec06-a"

typedef char nova_sust03_dyn_lang_len_check[(sizeof(NOVA_SUST03_DYN_LANG_NAME) > 1u &&
                                             sizeof(NOVA_SUST03_DYN_LANG_NAME) - 1u <= NOVA_EXT_MAX_LANGUAGE_NAME)
                                                ? 1
                                                : -1];
typedef char nova_sust03_rec06_lang_len_check[(sizeof(NOVA_SUST03_REC06_LANG_NAME) > 1u &&
                                               sizeof(NOVA_SUST03_REC06_LANG_NAME) - 1u <= NOVA_EXT_MAX_LANGUAGE_NAME)
                                                  ? 1
                                                  : -1];

/* Static C99 plugin entry points used on Emscripten WASM. */
typedef struct NovaSust03Audit {
    uint32_t created;
    uint32_t restored;
    uint32_t freed;
} NovaSust03Audit;

extern const NovaExtensionIdentity nova_sust03_v1_identity;
extern const NovaExtensionIdentity nova_sust03_v2_identity;
extern NovaSust03Audit nova_sust03_v1_audit;
extern NovaSust03Audit nova_sust03_v2_audit;

int32_t nova_sust03_v1_entry(const NovaExtensionInitInfo* init_info);
int32_t nova_sust03_v2_entry(const NovaExtensionInitInfo* init_info);
int32_t nova_sust03_bad_major_entry(const NovaExtensionInitInfo* init_info);
int32_t nova_sust03_short_struct_entry(const NovaExtensionInitInfo* init_info);
int32_t nova_sust03_partial_fail_entry(const NovaExtensionInitInfo* init_info);
int32_t nova_sust03_rec06_ok_entry(const NovaExtensionInitInfo* init_info);

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info);
#endif

#ifdef __cplusplus
}
#endif

#endif /* NOVA_SUST03_PLUGINS_H */
