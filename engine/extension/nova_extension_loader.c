#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(__wasm__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "nova_extension_loader.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__) || defined(__wasm__) || defined(NOVA_EXT_FORCE_STATIC_PLUGINS)
#define NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED 1
#elif defined(_WIN32)
#define NOVA_DYNAMIC_LOADER_BACKEND_WIN32 1
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
#define NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED 1
#else
#define NOVA_DYNAMIC_LOADER_BACKEND_POSIX 1
#endif
#elif defined(__unix__) || defined(__linux__) || defined(__ANDROID__)
#define NOVA_DYNAMIC_LOADER_BACKEND_POSIX 1
#else
#define NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED 1
#endif

#if defined(NOVA_DYNAMIC_LOADER_BACKEND_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if defined(_MSC_VER)
#pragma warning(push, 3)
#endif
#include <windows.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
typedef char nova_check_win32_farproc_size[(sizeof(FARPROC) == sizeof(NovaExtensionEntryFn) &&
                                            sizeof(FARPROC) == sizeof(NovaProcFn))
                                               ? 1
                                               : -1];
#elif defined(NOVA_DYNAMIC_LOADER_BACKEND_POSIX)
#include <dlfcn.h>
typedef char nova_check_posix_dlsym_size[(sizeof(void*) == sizeof(NovaExtensionEntryFn) &&
                                          sizeof(void*) == sizeof(NovaProcFn))
                                             ? 1
                                             : -1];
#endif

static uint32_t g_active_dynamic_handles = 0u;

static void copy_diag(char* dst, uint32_t cap, const char* msg) {
    size_t len;
    if (dst == NULL || cap == 0u) {
        return;
    }
    if (msg == NULL) {
        dst[0] = '\0';
        return;
    }
    len = strlen(msg);
    if (len >= (size_t)cap) {
        len = (size_t)cap - 1u;
    }
    if (len > 0u) {
        memcpy(dst, msg, len);
    }
    dst[len] = '\0';
}

static void record_diag(NovaDynamicLibrary* lib, char* out_diag, uint32_t out_cap, const char* msg) {
    if (lib != NULL) {
        copy_diag(lib->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, msg);
    }
    copy_diag(out_diag, out_cap, msg);
}

#if !defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
/* Strict RFC 3629 UTF-8 byte sequence validator (rejects overlongs, surrogates, > U+10FFFF). */
static int validate_utf8(const char* text, uint32_t len) {
    uint32_t i = 0u;
    while (i < len) {
        unsigned char c = (unsigned char)text[i];
        if (c == 0u) {
            return 0;
        }
        if (c < 0x80u) {
            i += 1u;
        } else if ((c & 0xE0u) == 0xC0u) {
            unsigned char c1;
            if (i + 1u >= len) {
                return 0;
            }
            c1 = (unsigned char)text[i + 1u];
            if ((c1 & 0xC0u) != 0x80u || c < 0xC2u) {
                return 0;
            }
            i += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            unsigned char c1;
            unsigned char c2;
            uint32_t cp;
            if (i + 2u >= len) {
                return 0;
            }
            c1 = (unsigned char)text[i + 1u];
            c2 = (unsigned char)text[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) {
                return 0;
            }
            cp = ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(c1 & 0x3Fu) << 6) | (uint32_t)(c2 & 0x3Fu);
            if (cp < 0x0800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                return 0;
            }
            i += 3u;
        } else if ((c & 0xF8u) == 0xF0u) {
            unsigned char c1;
            unsigned char c2;
            unsigned char c3;
            uint32_t cp;
            if (i + 3u >= len) {
                return 0;
            }
            c1 = (unsigned char)text[i + 1u];
            c2 = (unsigned char)text[i + 2u];
            c3 = (unsigned char)text[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
                return 0;
            }
            cp = ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(c1 & 0x3Fu) << 12) |
                 ((uint32_t)(c2 & 0x3Fu) << 6) | (uint32_t)(c3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) {
                return 0;
            }
            i += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

static int32_t resolve_spec_path(const NovaDynamicPluginSpec* spec, char* out_path, uint32_t* out_len,
                                 char* out_diag, uint32_t diag_cap) {
    size_t len;
    if (spec == NULL) {
        copy_diag(out_diag, diag_cap, "dynamic plugin spec is null");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (spec->struct_size < NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE) {
        copy_diag(out_diag, diag_cap, "dynamic plugin spec struct_size is shorter than required prefix");
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    if (spec->library_path == NULL) {
        copy_diag(out_diag, diag_cap, "dynamic plugin library_path is null");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (spec->library_path_len == 0u) {
        len = strlen(spec->library_path);
    } else {
        len = (size_t)spec->library_path_len;
        if (memchr(spec->library_path, '\0', len) != NULL) {
            copy_diag(out_diag, diag_cap, "dynamic plugin library_path contains embedded NUL");
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
    }
    if (len == 0u || len >= (size_t)NOVA_DYNAMIC_PATH_CAPACITY) {
        copy_diag(out_diag, diag_cap, "dynamic plugin library_path is empty or exceeds capacity");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (!validate_utf8(spec->library_path, (uint32_t)len)) {
        copy_diag(out_diag, diag_cap, "dynamic plugin library_path is not valid UTF-8");
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    memcpy(out_path, spec->library_path, len);
    out_path[len] = '\0';
    *out_len = (uint32_t)len;
    return NOVA_EXT_OK;
}
#endif

static int32_t resolve_symbol_name(const char* raw, uint32_t raw_len, char* out_buf, uint32_t out_cap) {
    size_t len;
    if (raw == NULL) {
        copy_diag(out_buf, out_cap, NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL);
        return NOVA_EXT_OK;
    }
    if (raw_len == 0u) {
        len = strlen(raw);
        if (len == 0u) {
            copy_diag(out_buf, out_cap, NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL);
            return NOVA_EXT_OK;
        }
    } else {
        len = (size_t)raw_len;
        if (memchr(raw, '\0', len) != NULL) {
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
    }
    if (len >= (size_t)out_cap) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    memcpy(out_buf, raw, len);
    out_buf[len] = '\0';
    return NOVA_EXT_OK;
}

#if defined(NOVA_DYNAMIC_LOADER_BACKEND_WIN32)
static void format_win32_error(DWORD err_code, char* out_buf, uint32_t cap) {
    char sys_msg[160];
    DWORD chars;
    size_t len;
    if (out_buf == NULL || cap == 0u) {
        return;
    }
    memset(sys_msg, 0, sizeof(sys_msg));
    chars = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err_code,
                           MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), sys_msg,
                           (DWORD)(sizeof(sys_msg) - 1u), NULL);
    if (chars == 0u) {
        snprintf(out_buf, (size_t)cap, "win32 error %lu", (unsigned long)err_code);
        return;
    }
    len = (size_t)chars;
    while (len > 0u &&
           (sys_msg[len - 1u] == '\r' || sys_msg[len - 1u] == '\n' || sys_msg[len - 1u] == ' ')) {
        sys_msg[--len] = '\0';
    }
    snprintf(out_buf, (size_t)cap, "win32 error %lu: %s", (unsigned long)err_code, sys_msg);
}
#endif

uint32_t NovaDynamicPlugin_IsSupported(void) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    return 0u;
#else
    return 1u;
#endif
}

uint32_t NovaDynamicPlugin_ActiveHandleCount(void) {
    return g_active_dynamic_handles;
}

const char* NovaDynamicPlugin_Diagnostic(const NovaDynamicLibrary* library) {
    if (library == NULL) {
        return "";
    }
    return library->diagnostic;
}

int32_t NovaDynamicPlugin_Open(const NovaDynamicPluginSpec* spec, NovaDynamicLibrary* out_library,
                               char* out_diagnostic, uint32_t diagnostic_capacity) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)spec;
    if (out_library != NULL) {
        memset(out_library, 0, sizeof(*out_library));
    }
    record_diag(out_library, out_diagnostic, diagnostic_capacity,
                "dynamic native plugin loading is unsupported on static/WASM targets");
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    char path_buf[NOVA_DYNAMIC_PATH_CAPACITY];
    uint32_t path_len = 0u;
    int32_t status;
    char diag_buf[NOVA_EXT_DIAGNOSTIC_CAPACITY];

    if (out_library == NULL) {
        copy_diag(out_diagnostic, diagnostic_capacity, "out_library is null");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_library->magic == NOVA_DYNAMIC_LIBRARY_MAGIC && out_library->os_handle != NULL) {
        record_diag(out_library, out_diagnostic, diagnostic_capacity,
                    "dynamic library handle is already open");
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    memset(out_library, 0, sizeof(*out_library));
    memset(diag_buf, 0, sizeof(diag_buf));

    status = resolve_spec_path(spec, path_buf, &path_len, diag_buf, (uint32_t)sizeof(diag_buf));
    if (status != NOVA_EXT_OK) {
        record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
        return status;
    }

    if (spec->validate_pre_load != NULL) {
        char val_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
        memset(val_diag, 0, sizeof(val_diag));
        status = spec->validate_pre_load(path_buf, path_len, spec->validator_user_data, val_diag,
                                         (uint32_t)sizeof(val_diag));
        if (status != NOVA_EXT_OK) {
            if (val_diag[0] == '\0') {
                copy_diag(val_diag, (uint32_t)sizeof(val_diag),
                          "pre-load validator rejected dynamic plugin");
            }
            record_diag(out_library, out_diagnostic, diagnostic_capacity, val_diag);
            return status;
        }
    }

#if defined(NOVA_DYNAMIC_LOADER_BACKEND_WIN32)
    {
        int wlen;
        wchar_t* wpath;
        HMODULE mod;
        wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_buf, (int)path_len, NULL, 0);
        if (wlen <= 0) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "failed converting UTF-8 library path to UTF-16");
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
        wpath = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
        if (wpath == NULL) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "out of memory converting library path");
            return NOVA_EXT_ERR_OUT_OF_MEMORY;
        }
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_buf, (int)path_len, wpath, wlen) !=
            wlen) {
            free(wpath);
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "UTF-8 to UTF-16 conversion length mismatch");
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
        wpath[wlen] = L'\0';
        SetLastError(0u);
        mod = LoadLibraryW(wpath);
        if (mod == NULL) {
            DWORD err = GetLastError();
            char win_err[192];
            format_win32_error(err, win_err, (uint32_t)sizeof(win_err));
            snprintf(diag_buf, sizeof(diag_buf), "LoadLibraryW failed (%s)", win_err);
            free(wpath);
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            if (err == ERROR_MOD_NOT_FOUND || err == ERROR_FILE_NOT_FOUND ||
                err == ERROR_PATH_NOT_FOUND) {
                return NOVA_EXT_ERR_NOT_FOUND;
            }
            return NOVA_EXT_ERR_LOAD_FAILED;
        }
        free(wpath);
        out_library->magic = NOVA_DYNAMIC_LIBRARY_MAGIC;
        out_library->os_handle = (void*)mod;
        memcpy(out_library->path, path_buf, (size_t)path_len + 1u);
        out_library->diagnostic[0] = '\0';
        g_active_dynamic_handles += 1u;
        copy_diag(out_diagnostic, diagnostic_capacity, "");
        return NOVA_EXT_OK;
    }
#elif defined(NOVA_DYNAMIC_LOADER_BACKEND_POSIX)
    {
        void* handle;
        (void)dlerror();
        handle = dlopen(path_buf, RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            const char* err = dlerror();
            FILE* probe = fopen(path_buf, "rb");
            int exists = probe != NULL ? 1 : 0;
            if (probe != NULL) {
                fclose(probe);
            }
            snprintf(diag_buf, sizeof(diag_buf), "dlopen failed: %s",
                     err != NULL ? err : "unknown dlopen error");
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            return exists ? NOVA_EXT_ERR_LOAD_FAILED : NOVA_EXT_ERR_NOT_FOUND;
        }
        out_library->magic = NOVA_DYNAMIC_LIBRARY_MAGIC;
        out_library->os_handle = handle;
        memcpy(out_library->path, path_buf, (size_t)path_len + 1u);
        out_library->diagnostic[0] = '\0';
        g_active_dynamic_handles += 1u;
        copy_diag(out_diagnostic, diagnostic_capacity, "");
        return NOVA_EXT_OK;
    }
#endif
#endif
}

int32_t NovaDynamicPlugin_ResolveProc(NovaDynamicLibrary* library, const char* symbol_name,
                                      NovaProcFn* out_proc) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)symbol_name;
    if (out_proc != NULL) {
        *out_proc = NULL;
    }
    if (library != NULL) {
        copy_diag(library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic symbol resolution is unsupported on static/WASM targets");
    }
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    int32_t status;
    if (out_proc != NULL) {
        *out_proc = NULL;
    }
    if (library == NULL || out_proc == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (library->magic != NOVA_DYNAMIC_LIBRARY_MAGIC || library->os_handle == NULL) {
        copy_diag(library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "cannot resolve symbol from closed dynamic library");
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    status = resolve_symbol_name(symbol_name, 0u, sym_buf, (uint32_t)sizeof(sym_buf));
    if (status != NOVA_EXT_OK) {
        copy_diag(library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, "invalid dynamic symbol name");
        return status;
    }

#if defined(NOVA_DYNAMIC_LOADER_BACKEND_WIN32)
    {
        FARPROC raw_proc;
        NovaProcFn typed_proc = NULL;
        SetLastError(0u);
        raw_proc = GetProcAddress((HMODULE)library->os_handle, sym_buf);
        if (raw_proc == NULL) {
            DWORD err = GetLastError();
            snprintf(library->diagnostic, sizeof(library->diagnostic),
                     "missing plugin symbol '%s' (win32 error %lu)", sym_buf, (unsigned long)err);
            return NOVA_EXT_ERR_MISSING_SYMBOL;
        }
        memcpy(&typed_proc, &raw_proc, sizeof(typed_proc));
        *out_proc = typed_proc;
        library->diagnostic[0] = '\0';
        return NOVA_EXT_OK;
    }
#elif defined(NOVA_DYNAMIC_LOADER_BACKEND_POSIX)
    {
        void* raw_sym;
        const char* err;
        NovaProcFn typed_proc = NULL;
        (void)dlerror();
        raw_sym = dlsym(library->os_handle, sym_buf);
        err = dlerror();
        if (err != NULL || raw_sym == NULL) {
            snprintf(library->diagnostic, sizeof(library->diagnostic),
                     "missing plugin symbol '%s': %s", sym_buf, err != NULL ? err : "symbol is null");
            return NOVA_EXT_ERR_MISSING_SYMBOL;
        }
        memcpy(&typed_proc, &raw_sym, sizeof(typed_proc));
        *out_proc = typed_proc;
        library->diagnostic[0] = '\0';
        return NOVA_EXT_OK;
    }
#endif
#endif
}

int32_t NovaDynamicPlugin_ResolveEntry(NovaDynamicLibrary* library, const char* symbol_name,
                                       NovaExtensionEntryFn* out_entry) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)symbol_name;
    if (out_entry != NULL) {
        *out_entry = NULL;
    }
    if (library != NULL) {
        copy_diag(library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic entry resolution is unsupported on static/WASM targets");
    }
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    NovaProcFn proc = NULL;
    NovaExtensionEntryFn entry = NULL;
    int32_t status;
    if (out_entry != NULL) {
        *out_entry = NULL;
    }
    if (library == NULL || out_entry == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = NovaDynamicPlugin_ResolveProc(library, symbol_name, &proc);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    memcpy(&entry, &proc, sizeof(entry));
    *out_entry = entry;
    return NOVA_EXT_OK;
#endif
}

int32_t NovaDynamicPlugin_Close(NovaDynamicLibrary* library) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    if (library != NULL) {
        copy_diag(library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic library close is unsupported on static/WASM targets");
    }
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    if (library == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (library->magic != NOVA_DYNAMIC_LIBRARY_MAGIC || library->os_handle == NULL) {
        copy_diag(library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic library is not open");
        return NOVA_EXT_ERR_INVALID_STATE;
    }

#if defined(NOVA_DYNAMIC_LOADER_BACKEND_WIN32)
    SetLastError(0u);
    if (!FreeLibrary((HMODULE)library->os_handle)) {
        DWORD err = GetLastError();
        char win_err[192];
        format_win32_error(err, win_err, (uint32_t)sizeof(win_err));
        snprintf(library->diagnostic, sizeof(library->diagnostic), "FreeLibrary failed (%s)", win_err);
        return NOVA_EXT_ERR_INVALID_STATE;
    }
#elif defined(NOVA_DYNAMIC_LOADER_BACKEND_POSIX)
    if (dlclose(library->os_handle) != 0) {
        const char* err = dlerror();
        snprintf(library->diagnostic, sizeof(library->diagnostic), "dlclose failed: %s",
                 err != NULL ? err : "unknown dlclose error");
        return NOVA_EXT_ERR_INVALID_STATE;
    }
#endif

    if (g_active_dynamic_handles > 0u) {
        g_active_dynamic_handles -= 1u;
    }
    library->os_handle = NULL;
    library->magic = 0u;
    library->path[0] = '\0';
    library->diagnostic[0] = '\0';
    return NOVA_EXT_OK;
#endif
}

static int32_t nova_dynamic_library_release_owned(void* library_ptr) {
    NovaDynamicLibrary* lib = (NovaDynamicLibrary*)library_ptr;
    int32_t status;
    if (lib == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = NovaDynamicPlugin_Close(lib);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    free(lib);
    return NOVA_EXT_OK;
}

int32_t NovaDynamicPlugin_LoadIntoHost(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       NovaDynamicLibrary* out_library,
                                       NovaNegotiationResult* out_negotiation) {
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    char open_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaExtensionEntryFn entry = NULL;
    int32_t status;

    if (out_negotiation != NULL) {
        memset(out_negotiation, 0, sizeof(*out_negotiation));
    }
    if (!NovaDynamicPlugin_IsSupported()) {
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_UNSUPPORTED;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "dynamic native plugin loading is unsupported on static/WASM targets");
        }
        return NOVA_EXT_ERR_UNSUPPORTED;
    }
    if (host == NULL || info == NULL || host_profile == NULL || plugin_contract == NULL || spec == NULL ||
        out_library == NULL) {
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_INVALID_ARGUMENT;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "missing required argument for dynamic host load");
        }
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (spec->struct_size < NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE) {
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_SHORT_STRUCT;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "dynamic plugin spec struct_size is shorter than required prefix");
        }
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    status = resolve_symbol_name(spec->entry_symbol, spec->entry_symbol_len, sym_buf,
                                 (uint32_t)sizeof(sym_buf));
    if (status != NOVA_EXT_OK) {
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "invalid dynamic plugin entry_symbol");
        }
        return status;
    }

    memset(open_diag, 0, sizeof(open_diag));
    status = NovaDynamicPlugin_Open(spec, out_library, open_diag, (uint32_t)sizeof(open_diag));
    if (status != NOVA_EXT_OK) {
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        }
        return status;
    }

    status = NovaDynamicPlugin_ResolveEntry(out_library, sym_buf, &entry);
    if (status != NOVA_EXT_OK) {
        char resolve_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
        copy_diag(resolve_diag, (uint32_t)sizeof(resolve_diag), out_library->diagnostic);
        (void)NovaDynamicPlugin_Close(out_library);
        copy_diag(out_library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, resolve_diag);
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, resolve_diag);
        }
        return status;
    }

    status = NovaExtensionHost_InvokeEntryNegotiated(host, info, host_profile, plugin_contract, entry,
                                                     out_negotiation);
    if (status != NOVA_EXT_OK) {
        const char* detail = out_negotiation != NULL && out_negotiation->diagnostic[0] != '\0'
                                 ? out_negotiation->diagnostic
                                 : NovaExtensionHost_Diagnostic(host);
        char fail_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
        copy_diag(fail_diag, (uint32_t)sizeof(fail_diag), detail);
        (void)NovaDynamicPlugin_Close(out_library);
        copy_diag(out_library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, fail_diag);
        return status;
    }

    return NOVA_EXT_OK;
}

int32_t NovaDynamicPlugin_LoadIntoSlot(NovaExtensionSlot* slot,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaExtensionIdentity* host_identity,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       const NovaExtensionIdentity* plugin_identity,
                                       const NovaExtensionState* initial_states,
                                       uint32_t initial_state_count, uint64_t baseline,
                                       NovaNegotiationResult* out_negotiation) {
    NovaNegotiationResult local_neg;
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    char open_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaDynamicLibrary* lib;
    NovaExtensionEntryFn entry = NULL;
    NovaExtensionImage image;
    int32_t status;

    memset(&local_neg, 0, sizeof(local_neg));
    if (out_negotiation != NULL) {
        memset(out_negotiation, 0, sizeof(*out_negotiation));
    }
    if (!NovaDynamicPlugin_IsSupported()) {
        local_neg.status = NOVA_EXT_ERR_UNSUPPORTED;
        copy_diag(local_neg.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin loading is unsupported on static/WASM targets");
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_UNSUPPORTED;
    }
    if (slot == NULL || host_profile == NULL || host_identity == NULL || plugin_contract == NULL ||
        spec == NULL || plugin_identity == NULL) {
        local_neg.status = NOVA_EXT_ERR_INVALID_ARGUMENT;
        copy_diag(local_neg.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "missing required argument for dynamic slot load");
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (spec->struct_size < NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE) {
        local_neg.status = NOVA_EXT_ERR_SHORT_STRUCT;
        copy_diag(local_neg.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic plugin spec struct_size is shorter than required prefix");
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    status = resolve_symbol_name(spec->entry_symbol, spec->entry_symbol_len, sym_buf,
                                 (uint32_t)sizeof(sym_buf));
    if (status != NOVA_EXT_OK) {
        local_neg.status = status;
        copy_diag(local_neg.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "invalid dynamic plugin entry_symbol");
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return status;
    }

    status = NovaExtension_NegotiateContract(host_profile, plugin_contract, &local_neg);
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, local_neg.diagnostic);
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return status;
    }
    if (local_neg.negotiated_abi.major != NOVA_EXT_ABI_MAJOR) {
        local_neg.status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        snprintf(local_neg.diagnostic, sizeof(local_neg.diagnostic),
                 "runtime host only supports ABI major %u", (unsigned)NOVA_EXT_ABI_MAJOR);
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, local_neg.diagnostic);
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
    }
    if (out_negotiation != NULL) {
        *out_negotiation = local_neg;
    }

    lib = (NovaDynamicLibrary*)calloc(1u, sizeof(*lib));
    if (lib == NULL) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "out of memory allocating dynamic library state");
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    lib->owned_by_loader = 1u;

    memset(open_diag, 0, sizeof(open_diag));
    status = NovaDynamicPlugin_Open(spec, lib, open_diag, (uint32_t)sizeof(open_diag));
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        }
        free(lib);
        return status;
    }
    lib->owned_by_loader = 1u;

    status = NovaDynamicPlugin_ResolveEntry(lib, sym_buf, &entry);
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, lib->diagnostic);
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, lib->diagnostic);
        }
        (void)NovaDynamicPlugin_Close(lib);
        free(lib);
        return status;
    }

    memset(&image, 0, sizeof(image));
    image.entry = entry;
    image.identity = *plugin_identity;
    image.library = lib;
    image.release = nova_dynamic_library_release_owned;

    status = NovaExtension_Prepare(slot, host_identity, &image, initial_states, initial_state_count,
                                   baseline);
    if (status != NOVA_EXT_OK) {
        if (image.library != NULL) {
            (void)NovaDynamicPlugin_Close(lib);
            free(lib);
        }
        return status;
    }

    status = NovaExtension_Stop(slot);
    if (status == NOVA_EXT_OK) {
        status = NovaExtension_Drain(slot);
    }
    if (status == NOVA_EXT_OK) {
        status = NovaExtension_Publish(slot, baseline);
    }
    if (status != NOVA_EXT_OK) {
        (void)NovaExtension_Abort(slot);
        return status;
    }

    return NOVA_EXT_OK;
}

int32_t NovaDynamicPlugin_UpgradeInHost(NovaExtensionSlot* slot,
                                        const NovaExtensionHostProfile* host_profile,
                                        const NovaExtensionIdentity* host_identity,
                                        const NovaPluginContract* candidate_contract,
                                        const NovaDynamicPluginSpec* candidate_spec,
                                        const NovaExtensionIdentity* candidate_identity,
                                        uint64_t baseline, NovaUpgradeExportStateFn export_state,
                                        NovaUpgradeImportStateFn import_state,
                                        void* migration_user_data, NovaUpgradeResult* out_result) {
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    char open_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaNegotiationResult pre_neg;
    NovaDynamicLibrary* lib;
    NovaExtensionEntryFn entry = NULL;
    NovaExtensionImage candidate_image;
    NovaUpgradeRequest req;
    int32_t status;

    if (out_result != NULL) {
        memset(out_result, 0, sizeof(*out_result));
    }
    if (!NovaDynamicPlugin_IsSupported()) {
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_UNSUPPORTED;
            out_result->cause_status = NOVA_EXT_ERR_UNSUPPORTED;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "dynamic native plugin upgrade is unsupported on static/WASM targets");
        }
        return NOVA_EXT_ERR_UNSUPPORTED;
    }
    if (slot == NULL || host_profile == NULL || host_identity == NULL || candidate_contract == NULL ||
        candidate_spec == NULL || candidate_identity == NULL) {
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_INVALID_ARGUMENT;
            out_result->cause_status = NOVA_EXT_ERR_INVALID_ARGUMENT;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "missing required argument for dynamic plugin upgrade");
        }
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (candidate_spec->struct_size < NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE) {
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_SHORT_STRUCT;
            out_result->cause_status = NOVA_EXT_ERR_SHORT_STRUCT;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "dynamic plugin spec struct_size is shorter than required prefix");
        }
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    status = resolve_symbol_name(candidate_spec->entry_symbol, candidate_spec->entry_symbol_len,
                                 sym_buf, (uint32_t)sizeof(sym_buf));
    if (status != NOVA_EXT_OK) {
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "invalid candidate dynamic plugin entry_symbol");
        }
        return status;
    }

    /* Fail closed on contract incompatibility before opening the candidate OS library. */
    memset(&pre_neg, 0, sizeof(pre_neg));
    status = NovaExtension_NegotiateContract(host_profile, candidate_contract, &pre_neg);
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, pre_neg.diagnostic);
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, pre_neg.diagnostic);
        }
        return status;
    }

    lib = (NovaDynamicLibrary*)calloc(1u, sizeof(*lib));
    if (lib == NULL) {
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_OUT_OF_MEMORY;
            out_result->cause_status = NOVA_EXT_ERR_OUT_OF_MEMORY;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "out of memory allocating candidate dynamic library");
        }
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    lib->owned_by_loader = 1u;

    memset(open_diag, 0, sizeof(open_diag));
    status = NovaDynamicPlugin_Open(candidate_spec, lib, open_diag, (uint32_t)sizeof(open_diag));
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        }
        free(lib);
        return status;
    }
    lib->owned_by_loader = 1u;

    status = NovaDynamicPlugin_ResolveEntry(lib, sym_buf, &entry);
    if (status != NOVA_EXT_OK) {
        char sym_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
        copy_diag(sym_diag, (uint32_t)sizeof(sym_diag), lib->diagnostic);
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, sym_diag);
        (void)NovaDynamicPlugin_Close(lib);
        free(lib);
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, sym_diag);
        }
        return status;
    }

    memset(&candidate_image, 0, sizeof(candidate_image));
    candidate_image.entry = entry;
    candidate_image.identity = *candidate_identity;
    candidate_image.library = lib;
    candidate_image.release = nova_dynamic_library_release_owned;

    memset(&req, 0, sizeof(req));
    req.struct_size = (uint32_t)sizeof(req);
    req.host_profile = host_profile;
    req.host_identity = host_identity;
    req.candidate_contract = candidate_contract;
    req.candidate_image = &candidate_image;
    req.baseline = baseline;
    req.export_state = export_state;
    req.import_state = import_state;
    req.migration_user_data = migration_user_data;

    status = NovaExtension_ExecuteUpgrade(slot, &req, out_result);
    /* If ExecuteUpgrade failed before taking ownership of candidate_image.library
     * (e.g., active leases blocked drain, identity mismatch, or export failed),
     * close the candidate OS library immediately so zero handles leak.
     * If ExecuteUpgrade DID take ownership, it already released candidate on
     * rollback/failure OR released the old active library after commit. */
    if (candidate_image.library != NULL) {
        (void)NovaDynamicPlugin_Close(lib);
        free(lib);
    }
    return status;
}
