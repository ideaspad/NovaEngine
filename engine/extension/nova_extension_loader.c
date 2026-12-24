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
#include <errno.h>
#include <sys/stat.h>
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

static int is_ascii_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int is_path_sep(char c) {
    return c == '/' || c == '\\';
}

/* Bounded string length check that NEVER scans beyond max_exclusive and checks bounds BEFORE memchr. */
static int32_t bounded_str_len(const char* text, uint32_t explicit_len, size_t max_exclusive,
                               size_t* out_len) {
    size_t len = 0u;
    if (text == NULL || out_len == NULL || max_exclusive == 0u) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (explicit_len == 0u) {
        while (len < max_exclusive && text[len] != '\0') {
            len += 1u;
        }
        if (len >= max_exclusive) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    } else {
        len = (size_t)explicit_len;
        if (len >= max_exclusive) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (memchr(text, '\0', len) != NULL) {
            return NOVA_EXT_ERR_INVALID_ENCODING;
        }
    }
    *out_len = len;
    return NOVA_EXT_OK;
}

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

static int32_t validate_path_core(const char* path, uint32_t path_len, uint32_t require_relative,
                                  uint32_t allow_trailing_sep, size_t* out_len, char* out_diag,
                                  uint32_t diag_cap) {
    size_t len = 0u;
    size_t i;
    size_t seg_start;
    int has_drive_prefix;
    int is_leading_sep;
    int32_t status;

    if (path == NULL) {
        copy_diag(out_diag, diag_cap, "dynamic plugin path is null");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    status = bounded_str_len(path, path_len, (size_t)NOVA_DYNAMIC_PATH_CAPACITY, &len);
    if (status == NOVA_EXT_ERR_INVALID_ENCODING) {
        copy_diag(out_diag, diag_cap, "dynamic plugin path contains embedded NUL");
        return status;
    }
    if (status != NOVA_EXT_OK || len == 0u) {
        copy_diag(out_diag, diag_cap, "dynamic plugin path is empty or exceeds capacity");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (!validate_utf8(path, (uint32_t)len)) {
        copy_diag(out_diag, diag_cap, "dynamic plugin path is not valid UTF-8");
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }

    for (i = 0u; i < len; ++i) {
        unsigned char uc = (unsigned char)path[i];
        if (uc < 0x20u || uc == 0x7Fu) {
            copy_diag(out_diag, diag_cap, "dynamic plugin path contains forbidden control character");
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }
    }

    /* Block UNC paths (\\server\share, //server/share, /\, \/) and NT device prefixes (\\?\, \\.\, \??\). */
    if (len >= 2u && is_path_sep(path[0]) && is_path_sep(path[1])) {
        copy_diag(out_diag, diag_cap, "UNC or Windows device library path is forbidden");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if (len >= 4u && is_path_sep(path[0]) && path[1] == '?' && path[2] == '?' && is_path_sep(path[3])) {
        copy_diag(out_diag, diag_cap, "NT object namespace library path is forbidden");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }

    is_leading_sep = is_path_sep(path[0]);
    has_drive_prefix = (len >= 2u && is_ascii_alpha(path[0]) && path[1] == ':');

    if (require_relative != 0u && (is_leading_sep || has_drive_prefix)) {
        copy_diag(out_diag, diag_cap,
                  "absolute or drive-qualified library path rejected when relative path is required");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }

    /* Reject drive-relative paths (e.g. C:foo.dll) and NTFS alternate data streams (foo.dll:stream). */
    for (i = 0u; i < len; ++i) {
        if (path[i] == ':') {
            if (require_relative != 0u || !has_drive_prefix || i != 1u ||
                len < 3u || !is_path_sep(path[2])) {
                copy_diag(out_diag, diag_cap,
                          "drive-relative path or alternate data stream (':') is forbidden");
                return NOVA_EXT_ERR_VALIDATION_FAILED;
            }
        }
    }

    if (allow_trailing_sep == 0u && is_path_sep(path[len - 1u])) {
        copy_diag(out_diag, diag_cap, "dynamic plugin path must not end with a directory separator");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }

    /* Walk path segments past root prefix and forbid '..' traversal unconditionally. */
    if (has_drive_prefix) {
        seg_start = 3u;
    } else if (is_leading_sep) {
        seg_start = 1u;
    } else {
        seg_start = 0u;
    }

    for (i = seg_start; i <= len; ++i) {
        int at_sep = (i == len) || is_path_sep(path[i]);
        if (at_sep) {
            size_t seg_len = i - seg_start;
            if (seg_len == 2u && path[seg_start] == '.' && path[seg_start + 1u] == '.') {
                copy_diag(out_diag, diag_cap, "path traversal ('..') is forbidden in plugin path");
                return NOVA_EXT_ERR_VALIDATION_FAILED;
            }
            if (require_relative != 0u) {
                if (seg_len == 0u) {
                    copy_diag(out_diag, diag_cap, "empty path segment is forbidden in relative plugin path");
                    return NOVA_EXT_ERR_VALIDATION_FAILED;
                }
                if (seg_len == 1u && path[seg_start] == '.') {
                    copy_diag(out_diag, diag_cap, "dot segment ('.') is forbidden in relative plugin path");
                    return NOVA_EXT_ERR_VALIDATION_FAILED;
                }
            }
            seg_start = i + 1u;
        }
    }

    if (out_len != NULL) {
        *out_len = len;
    }
    copy_diag(out_diag, diag_cap, "");
    return NOVA_EXT_OK;
}

int32_t NovaDynamicPlugin_ValidatePath(const char* path, uint32_t path_len,
                                       uint32_t require_relative, char* out_diagnostic,
                                       uint32_t diagnostic_capacity) {
    return validate_path_core(path, path_len, require_relative, 0u, NULL, out_diagnostic,
                              diagnostic_capacity);
}

#if !defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)

static int is_ascii_digit(char c) {
    return (c >= '0' && c <= '9');
}

static int is_ascii_alnum(char c) {
    return is_ascii_alpha(c) || is_ascii_digit(c);
}

#define NOVA_DYNAMIC_KNOWN_FLAGS \
    (NOVA_DYNAMIC_FLAG_REQUIRE_RELATIVE_PATH | NOVA_DYNAMIC_FLAG_REQUIRE_SHA256 | \
     NOVA_DYNAMIC_FLAG_ALLOW_DOWNGRADE)

typedef struct NovaSpecExt {
    uint32_t flags;
    const char* base_dir;
    uint32_t base_dir_len;
    const char* expected_sha256;
    uint32_t expected_sha256_len;
    uint8_t expected_sha256_bytes[32];
    uint32_t has_sha256;
    char plugin_id[NOVA_EXT_MAX_PLUGIN_ID + 1u];
    uint32_t plugin_id_len;
    NovaAbiVersion plugin_version;
    uint32_t has_plugin_version;
} NovaSpecExt;

typedef struct NovaTrackedDynamicPlugin {
    uint32_t in_use;
    uint32_t pending_upgrade;
    uint32_t retired;
    NovaDynamicLibrary* library;
    void* os_handle;
    const NovaExtensionSlot* slot;
    char plugin_id[NOVA_EXT_MAX_PLUGIN_ID + 1u];
    uint32_t plugin_id_len;
    uint32_t has_identity;
    NovaExtensionIdentity identity;
    uint32_t has_version;
    NovaAbiVersion plugin_version;
} NovaTrackedDynamicPlugin;

static NovaTrackedDynamicPlugin g_tracked_plugins[NOVA_DYNAMIC_MAX_TRACKED_PLUGINS];

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (int)(c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (int)(c - 'A');
    }
    return -1;
}

static int parse_sha256_hex(const char* hex, size_t len, uint8_t out_bytes[32]) {
    size_t i;
    uint8_t nonzero = 0u;
    if (hex == NULL || len != (size_t)NOVA_DYNAMIC_SHA256_HEX_LENGTH || out_bytes == NULL) {
        return 0;
    }
    for (i = 0u; i < 32u; ++i) {
        int hi = hex_nibble(hex[i * 2u]);
        int lo = hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            return 0;
        }
        out_bytes[i] = (uint8_t)((hi << 4) | lo);
        nonzero |= out_bytes[i];
    }
    return nonzero != 0u ? 1 : 0;
}

static int validate_plugin_id_str(const char* id, size_t len) {
    size_t i;
    if (id == NULL || len == 0u || len > (size_t)NOVA_EXT_MAX_PLUGIN_ID) {
        return 0;
    }
    if (!is_ascii_alnum(id[0])) {
        return 0;
    }
    for (i = 0u; i < len; ++i) {
        char c = id[i];
        if (!is_ascii_alnum(c) && c != '.' && c != '_' && c != '-') {
            return 0;
        }
        if (c == '.' && i + 1u < len && id[i + 1u] == '.') {
            return 0;
        }
    }
    return 1;
}

static int32_t parse_spec_ext(const NovaDynamicPluginSpec* spec, NovaSpecExt* out_ext,
                              char* out_diag, uint32_t diag_cap) {
    size_t sz;
    memset(out_ext, 0, sizeof(*out_ext));
    if (spec == NULL) {
        copy_diag(out_diag, diag_cap, "dynamic plugin spec is null");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (spec->struct_size < NOVA_DYNAMIC_PLUGIN_SPEC_REQUIRED_SIZE) {
        copy_diag(out_diag, diag_cap, "dynamic plugin spec struct_size is shorter than required prefix");
        return NOVA_EXT_ERR_SHORT_STRUCT;
    }
    sz = (size_t)spec->struct_size;

    if (sz >= offsetof(NovaDynamicPluginSpec, flags) + sizeof(spec->flags)) {
        if ((spec->flags & ~NOVA_DYNAMIC_KNOWN_FLAGS) != 0u) {
            copy_diag(out_diag, diag_cap, "dynamic plugin spec contains unknown flags");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        out_ext->flags = spec->flags;
    }

    if (sz >= offsetof(NovaDynamicPluginSpec, base_dir_len) + sizeof(spec->base_dir_len)) {
        if (spec->base_dir == NULL && spec->base_dir_len != 0u) {
            copy_diag(out_diag, diag_cap, "base_dir is null with non-zero base_dir_len");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (spec->base_dir != NULL) {
            size_t b_len = 0u;
            int32_t st = bounded_str_len(spec->base_dir, spec->base_dir_len,
                                         (size_t)NOVA_DYNAMIC_PATH_CAPACITY, &b_len);
            if (st == NOVA_EXT_ERR_INVALID_ENCODING) {
                copy_diag(out_diag, diag_cap, "base_dir contains embedded NUL");
                return st;
            }
            if (st != NOVA_EXT_OK) {
                copy_diag(out_diag, diag_cap, "base_dir exceeds path capacity");
                return NOVA_EXT_ERR_INVALID_ARGUMENT;
            }
            if (b_len > 0u) {
                out_ext->base_dir = spec->base_dir;
                out_ext->base_dir_len = (uint32_t)b_len;
            }
        }
    }

    if (sz >= offsetof(NovaDynamicPluginSpec, expected_sha256_len) + sizeof(spec->expected_sha256_len)) {
        if (spec->expected_sha256 == NULL && spec->expected_sha256_len != 0u) {
            copy_diag(out_diag, diag_cap, "expected_sha256 is null with non-zero length");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (spec->expected_sha256 != NULL) {
            size_t s_len = 0u;
            int32_t st = bounded_str_len(spec->expected_sha256, spec->expected_sha256_len, 80u, &s_len);
            if (st == NOVA_EXT_ERR_INVALID_ENCODING) {
                copy_diag(out_diag, diag_cap, "expected_sha256 contains embedded NUL");
                return st;
            }
            if (st != NOVA_EXT_OK) {
                copy_diag(out_diag, diag_cap, "expected_sha256 exceeds valid hex digest length");
                return NOVA_EXT_ERR_VALIDATION_FAILED;
            }
            if (s_len > 0u) {
                if (!parse_sha256_hex(spec->expected_sha256, s_len, out_ext->expected_sha256_bytes)) {
                    copy_diag(out_diag, diag_cap,
                              "expected_sha256 must be a non-zero 64-character hex SHA-256 digest");
                    return NOVA_EXT_ERR_VALIDATION_FAILED;
                }
                out_ext->expected_sha256 = spec->expected_sha256;
                out_ext->expected_sha256_len = (uint32_t)s_len;
                out_ext->has_sha256 = 1u;
            }
        }
    }

    if ((out_ext->flags & NOVA_DYNAMIC_FLAG_REQUIRE_SHA256) != 0u && out_ext->has_sha256 == 0u) {
        copy_diag(out_diag, diag_cap, "NOVA_DYNAMIC_FLAG_REQUIRE_SHA256 set without expected_sha256");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }

    if (sz >= offsetof(NovaDynamicPluginSpec, plugin_id_len) + sizeof(spec->plugin_id_len)) {
        if (spec->plugin_id == NULL && spec->plugin_id_len != 0u) {
            copy_diag(out_diag, diag_cap, "plugin_id is null with non-zero length");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        if (spec->plugin_id != NULL) {
            size_t id_len = 0u;
            int32_t st = bounded_str_len(spec->plugin_id, spec->plugin_id_len,
                                         (size_t)NOVA_EXT_MAX_PLUGIN_ID + 1u, &id_len);
            if (st == NOVA_EXT_ERR_INVALID_ENCODING) {
                copy_diag(out_diag, diag_cap, "plugin_id contains embedded NUL");
                return st;
            }
            if (st != NOVA_EXT_OK) {
                copy_diag(out_diag, diag_cap, "plugin_id exceeds maximum length");
                return NOVA_EXT_ERR_INVALID_ARGUMENT;
            }
            if (id_len > 0u) {
                if (!validate_plugin_id_str(spec->plugin_id, id_len)) {
                    copy_diag(out_diag, diag_cap, "plugin_id contains invalid characters");
                    return NOVA_EXT_ERR_VALIDATION_FAILED;
                }
                memcpy(out_ext->plugin_id, spec->plugin_id, id_len);
                out_ext->plugin_id[id_len] = '\0';
                out_ext->plugin_id_len = (uint32_t)id_len;
            }
        }
    }

    if (sz >= offsetof(NovaDynamicPluginSpec, plugin_version) + sizeof(spec->plugin_version)) {
        if (spec->plugin_version.major != 0u || spec->plugin_version.minor != 0u) {
            out_ext->plugin_version = spec->plugin_version;
            out_ext->has_plugin_version = 1u;
        }
    }

    return NOVA_EXT_OK;
}

static int32_t resolve_spec_path(const NovaDynamicPluginSpec* spec, const NovaSpecExt* ext,
                                 char* out_path, uint32_t* out_len, char* out_diag,
                                 uint32_t diag_cap) {
    size_t rel_len = 0u;
    uint32_t require_rel;
    int32_t status;

    require_rel = ((ext->flags & NOVA_DYNAMIC_FLAG_REQUIRE_RELATIVE_PATH) != 0u ||
                   ext->base_dir != NULL)
                      ? 1u
                      : 0u;

    status = validate_path_core(spec->library_path, spec->library_path_len, require_rel, 0u,
                                &rel_len, out_diag, diag_cap);
    if (status != NOVA_EXT_OK) {
        return status;
    }

    if (ext->base_dir != NULL) {
        size_t base_len = 0u;
        int has_sep;
        size_t total;
        status = validate_path_core(ext->base_dir, ext->base_dir_len, 0u, 1u, &base_len, out_diag,
                                    diag_cap);
        if (status != NOVA_EXT_OK) {
            return status;
        }
        has_sep = is_path_sep(ext->base_dir[base_len - 1u]);
        total = base_len + (has_sep ? 0u : 1u) + rel_len;
        if (total >= (size_t)NOVA_DYNAMIC_PATH_CAPACITY) {
            copy_diag(out_diag, diag_cap, "joined base_dir and library_path exceed path capacity");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        memcpy(out_path, ext->base_dir, base_len);
        if (!has_sep) {
            out_path[base_len] = '/';
            memcpy(out_path + base_len + 1u, spec->library_path, rel_len);
        } else {
            memcpy(out_path + base_len, spec->library_path, rel_len);
        }
        out_path[total] = '\0';
        *out_len = (uint32_t)total;
        return NOVA_EXT_OK;
    }

    memcpy(out_path, spec->library_path, rel_len);
    out_path[rel_len] = '\0';
    *out_len = (uint32_t)rel_len;
    return NOVA_EXT_OK;
}

static int32_t resolve_symbol_name(const char* raw, uint32_t raw_len, char* out_buf, uint32_t out_cap) {
    size_t len = 0u;
    size_t i;
    int32_t status;
    if (raw == NULL) {
        if (raw_len != 0u) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        copy_diag(out_buf, out_cap, NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL);
        return NOVA_EXT_OK;
    }
    status = bounded_str_len(raw, raw_len, (size_t)out_cap, &len);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    if (len == 0u) {
        copy_diag(out_buf, out_cap, NOVA_DYNAMIC_PLUGIN_DEFAULT_SYMBOL);
        return NOVA_EXT_OK;
    }
    if (!is_ascii_alpha(raw[0]) && raw[0] != '_') {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    for (i = 1u; i < len; ++i) {
        if (!is_ascii_alnum(raw[i]) && raw[i] != '_') {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
    }
    memcpy(out_buf, raw, len);
    out_buf[len] = '\0';
    return NOVA_EXT_OK;
}

/* ---- Pure ISO C99 FIPS 180-4 SHA-256 implementation (zero heap allocation) ---- */

typedef struct NovaSha256Ctx {
    uint32_t state[8];
    uint64_t total_bytes;
    uint8_t block[64];
    uint32_t block_len;
} NovaSha256Ctx;

static const uint32_t k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t sha256_rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(NovaSha256Ctx* ctx, const uint8_t block[64]) {
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    uint32_t i;

    for (i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)block[i * 4u] << 24) | ((uint32_t)block[i * 4u + 1u] << 16) |
               ((uint32_t)block[i * 4u + 2u] << 8) | (uint32_t)block[i * 4u + 3u];
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = sha256_rotr(w[i - 15u], 7u) ^ sha256_rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = sha256_rotr(w[i - 2u], 17u) ^ sha256_rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for (i = 0u; i < 64u; ++i) {
        uint32_t S1 = sha256_rotr(e, 6u) ^ sha256_rotr(e, 11u) ^ sha256_rotr(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + k_sha256_k[i] + w[i];
        uint32_t S0 = sha256_rotr(a, 2u) ^ sha256_rotr(a, 13u) ^ sha256_rotr(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

static void sha256_init(NovaSha256Ctx* ctx) {
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->total_bytes = 0u;
    ctx->block_len = 0u;
}

static void sha256_update(NovaSha256Ctx* ctx, const uint8_t* data, size_t len) {
    size_t offset = 0u;
    ctx->total_bytes += (uint64_t)len;
    if (ctx->block_len > 0u) {
        size_t need = 64u - (size_t)ctx->block_len;
        size_t take = len < need ? len : need;
        memcpy(ctx->block + ctx->block_len, data, take);
        ctx->block_len += (uint32_t)take;
        offset += take;
        if (ctx->block_len == 64u) {
            sha256_transform(ctx, ctx->block);
            ctx->block_len = 0u;
        }
    }
    while (offset + 64u <= len) {
        sha256_transform(ctx, data + offset);
        offset += 64u;
    }
    if (offset < len) {
        size_t rem = len - offset;
        memcpy(ctx->block, data + offset, rem);
        ctx->block_len = (uint32_t)rem;
    }
}

static void sha256_final(NovaSha256Ctx* ctx, uint8_t out_digest[32]) {
    uint64_t total_bits = ctx->total_bytes * 8u;
    uint32_t i;
    ctx->block[ctx->block_len++] = 0x80u;
    if (ctx->block_len > 56u) {
        memset(ctx->block + ctx->block_len, 0, 64u - (size_t)ctx->block_len);
        sha256_transform(ctx, ctx->block);
        ctx->block_len = 0u;
    }
    memset(ctx->block + ctx->block_len, 0, 56u - (size_t)ctx->block_len);
    for (i = 0u; i < 8u; ++i) {
        ctx->block[56u + i] = (uint8_t)((total_bits >> ((7u - i) * 8u)) & 0xFFu);
    }
    sha256_transform(ctx, ctx->block);
    for (i = 0u; i < 8u; ++i) {
        out_digest[i * 4u + 0u] = (uint8_t)((ctx->state[i] >> 24) & 0xFFu);
        out_digest[i * 4u + 1u] = (uint8_t)((ctx->state[i] >> 16) & 0xFFu);
        out_digest[i * 4u + 2u] = (uint8_t)((ctx->state[i] >> 8) & 0xFFu);
        out_digest[i * 4u + 3u] = (uint8_t)(ctx->state[i] & 0xFFu);
    }
}

static int ct_equal_32(const uint8_t a[32], const uint8_t b[32]) {
    uint8_t diff = 0u;
    uint32_t i;
    for (i = 0u; i < 32u; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0u ? 1 : 0;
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

static int32_t utf8_to_wide_bounded(const char* path_buf, uint32_t path_len,
                                    wchar_t wpath[NOVA_DYNAMIC_PATH_CAPACITY], char* out_diag,
                                    uint32_t diag_cap) {
    int wlen;
    wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_buf, (int)path_len, NULL, 0);
    if (wlen <= 0 || wlen >= (int)NOVA_DYNAMIC_PATH_CAPACITY) {
        copy_diag(out_diag, diag_cap, "failed converting UTF-8 library path to UTF-16");
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_buf, (int)path_len, wpath, wlen) != wlen) {
        copy_diag(out_diag, diag_cap, "UTF-8 to UTF-16 conversion length mismatch");
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    wpath[wlen] = L'\0';
    return NOVA_EXT_OK;
}
#endif

static int32_t compute_file_sha256_bytes(const char* path_buf, uint32_t path_len,
                                         uint8_t out_digest[32], char* out_diag, uint32_t diag_cap) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_WIN32)
    wchar_t wpath[NOVA_DYNAMIC_PATH_CAPACITY];
    HANDLE h;
    LARGE_INTEGER file_size;
    NovaSha256Ctx ctx;
    uint8_t chunk[4096];
    uint64_t total_read = 0u;
    int32_t status;

    status = utf8_to_wide_bounded(path_buf, path_len, wpath, out_diag, diag_cap);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    SetLastError(0u);
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            copy_diag(out_diag, diag_cap, "plugin file not found during SHA-256 verification");
            return NOVA_EXT_ERR_NOT_FOUND;
        }
        copy_diag(out_diag, diag_cap, "failed opening plugin file for SHA-256 verification");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileSizeEx(h, &file_size)) {
        CloseHandle(h);
        copy_diag(out_diag, diag_cap, "plugin path is not a regular readable disk file");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if (file_size.QuadPart <= 0) {
        CloseHandle(h);
        copy_diag(out_diag, diag_cap, "plugin file is empty (0 bytes)");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if ((uint64_t)file_size.QuadPart > (uint64_t)NOVA_DYNAMIC_MAX_FILE_BYTES) {
        CloseHandle(h);
        copy_diag(out_diag, diag_cap, "plugin file exceeds maximum allowed size for SHA-256 verification");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    sha256_init(&ctx);
    for (;;) {
        DWORD got = 0u;
        if (!ReadFile(h, chunk, (DWORD)sizeof(chunk), &got, NULL)) {
            CloseHandle(h);
            copy_diag(out_diag, diag_cap, "I/O read error during plugin SHA-256 verification");
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }
        if (got == 0u) {
            break;
        }
        total_read += (uint64_t)got;
        if (total_read > (uint64_t)NOVA_DYNAMIC_MAX_FILE_BYTES) {
            CloseHandle(h);
            copy_diag(out_diag, diag_cap, "plugin file grew past maximum allowed size");
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }
        sha256_update(&ctx, chunk, (size_t)got);
    }
    CloseHandle(h);
    if (total_read == 0u) {
        copy_diag(out_diag, diag_cap, "plugin file is empty (0 bytes)");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    sha256_final(&ctx, out_digest);
    return NOVA_EXT_OK;
#elif defined(NOVA_DYNAMIC_LOADER_BACKEND_POSIX)
    struct stat st;
    FILE* f;
    NovaSha256Ctx ctx;
    uint8_t chunk[4096];
    uint64_t total_read = 0u;
    (void)path_len;

    if (stat(path_buf, &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            copy_diag(out_diag, diag_cap, "plugin file not found during SHA-256 verification");
            return NOVA_EXT_ERR_NOT_FOUND;
        }
        copy_diag(out_diag, diag_cap, "failed stating plugin file for SHA-256 verification");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if (!S_ISREG(st.st_mode)) {
        copy_diag(out_diag, diag_cap, "plugin path is not a regular file");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if (st.st_size <= 0) {
        copy_diag(out_diag, diag_cap, "plugin file is empty (0 bytes)");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if ((uint64_t)st.st_size > (uint64_t)NOVA_DYNAMIC_MAX_FILE_BYTES) {
        copy_diag(out_diag, diag_cap, "plugin file exceeds maximum allowed size for SHA-256 verification");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    f = fopen(path_buf, "rb");
    if (f == NULL) {
        if (errno == ENOENT || errno == ENOTDIR) {
            copy_diag(out_diag, diag_cap, "plugin file not found during SHA-256 verification");
            return NOVA_EXT_ERR_NOT_FOUND;
        }
        copy_diag(out_diag, diag_cap, "failed opening plugin file for SHA-256 verification");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    sha256_init(&ctx);
    for (;;) {
        size_t got = fread(chunk, 1u, sizeof(chunk), f);
        if (got > 0u) {
            total_read += (uint64_t)got;
            if (total_read > (uint64_t)NOVA_DYNAMIC_MAX_FILE_BYTES) {
                fclose(f);
                copy_diag(out_diag, diag_cap, "plugin file grew past maximum allowed size");
                return NOVA_EXT_ERR_VALIDATION_FAILED;
            }
            sha256_update(&ctx, chunk, got);
        }
        if (got < sizeof(chunk)) {
            if (ferror(f)) {
                fclose(f);
                copy_diag(out_diag, diag_cap, "I/O read error during plugin SHA-256 verification");
                return NOVA_EXT_ERR_VALIDATION_FAILED;
            }
            break;
        }
    }
    fclose(f);
    if (total_read == 0u) {
        copy_diag(out_diag, diag_cap, "plugin file is empty (0 bytes)");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    sha256_final(&ctx, out_digest);
    return NOVA_EXT_OK;
#endif
}

/* ---- Active dynamic plugin registry (duplicate plugin_id & downgrade tracking) ---- */

static NovaTrackedDynamicPlugin* find_tracked_by_plugin_id(const char* plugin_id, uint32_t len,
                                                           const NovaExtensionSlot* exclude_slot) {
    uint32_t i;
    if (plugin_id == NULL || len == 0u) {
        return NULL;
    }
    for (i = 0u; i < NOVA_DYNAMIC_MAX_TRACKED_PLUGINS; ++i) {
        NovaTrackedDynamicPlugin* e = &g_tracked_plugins[i];
        if (!e->in_use || e->retired) {
            continue;
        }
        if (exclude_slot != NULL && e->slot == exclude_slot) {
            continue;
        }
        if (e->plugin_id_len == len && memcmp(e->plugin_id, plugin_id, (size_t)len) == 0) {
            return e;
        }
    }
    return NULL;
}

static NovaTrackedDynamicPlugin* find_active_tracked_slot(const NovaExtensionSlot* slot) {
    uint32_t i;
    if (slot == NULL) {
        return NULL;
    }
    for (i = 0u; i < NOVA_DYNAMIC_MAX_TRACKED_PLUGINS; ++i) {
        NovaTrackedDynamicPlugin* e = &g_tracked_plugins[i];
        if (e->in_use && !e->retired && !e->pending_upgrade && e->slot == slot) {
            return e;
        }
    }
    return NULL;
}

static NovaTrackedDynamicPlugin* find_tracked_by_library(const NovaDynamicLibrary* library) {
    uint32_t i;
    if (library == NULL) {
        return NULL;
    }
    for (i = 0u; i < NOVA_DYNAMIC_MAX_TRACKED_PLUGINS; ++i) {
        NovaTrackedDynamicPlugin* e = &g_tracked_plugins[i];
        if (e->in_use && e->library == library) {
            return e;
        }
    }
    return NULL;
}

static NovaTrackedDynamicPlugin* find_free_tracked_slot(void) {
    uint32_t i;
    for (i = 0u; i < NOVA_DYNAMIC_MAX_TRACKED_PLUGINS; ++i) {
        if (!g_tracked_plugins[i].in_use) {
            return &g_tracked_plugins[i];
        }
    }
    return NULL;
}

static void unregister_tracked_library(const NovaDynamicLibrary* library) {
    uint32_t i;
    if (library == NULL) {
        return;
    }
    for (i = 0u; i < NOVA_DYNAMIC_MAX_TRACKED_PLUGINS; ++i) {
        if (g_tracked_plugins[i].in_use && g_tracked_plugins[i].library == library) {
            memset(&g_tracked_plugins[i], 0, sizeof(g_tracked_plugins[i]));
            return;
        }
    }
}

static const char* identity_compat_error(const NovaExtensionIdentity* host,
                                         const NovaExtensionIdentity* plugin) {
    if (host->major != plugin->major) {
        return "NOVA_GEN_API_MAJOR";
    }
    if (host->minor < plugin->minor) {
        return "NOVA_GEN_API_MINOR";
    }
    if (host->schema_version != plugin->schema_version) {
        return "NOVA_GEN_SCHEMA_VERSION";
    }
    if (host->sha256[64] != '\0' || strspn(host->sha256, "0123456789abcdef") != 64u ||
        memcmp(host->sha256, plugin->sha256, sizeof(host->sha256)) != 0) {
        return "NOVA_GEN_API_SCHEMA_SHA256";
    }
    return NULL;
}

static int is_identity_downgrade(const NovaExtensionIdentity* active_id,
                                 const NovaExtensionIdentity* candidate_id) {
    if (candidate_id->major < active_id->major) {
        return 1;
    }
    if (candidate_id->major > active_id->major) {
        return 0;
    }
    if (candidate_id->minor < active_id->minor) {
        return 1;
    }
    if (candidate_id->minor > active_id->minor) {
        return 0;
    }
    if (candidate_id->schema_version < active_id->schema_version) {
        return 1;
    }
    return 0;
}

static int is_abi_version_downgrade(NovaAbiVersion active_ver, NovaAbiVersion candidate_ver) {
    if (candidate_ver.major < active_ver.major) {
        return 1;
    }
    if (candidate_ver.major > active_ver.major) {
        return 0;
    }
    return candidate_ver.minor < active_ver.minor ? 1 : 0;
}

static int32_t open_internal(const NovaDynamicPluginSpec* spec, NovaDynamicLibrary* out_library,
                             const NovaExtensionSlot* owner_slot, uint32_t pending_upgrade,
                             const NovaExtensionIdentity* plugin_identity, char* out_diagnostic,
                             uint32_t diagnostic_capacity) {
    char path_buf[NOVA_DYNAMIC_PATH_CAPACITY];
    uint32_t path_len = 0u;
    int32_t status;
    char diag_buf[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaSpecExt ext;
    NovaTrackedDynamicPlugin* track_slot = NULL;
    int need_tracking;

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

    status = parse_spec_ext(spec, &ext, diag_buf, (uint32_t)sizeof(diag_buf));
    if (status != NOVA_EXT_OK) {
        record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
        return status;
    }

    status = resolve_spec_path(spec, &ext, path_buf, &path_len, diag_buf, (uint32_t)sizeof(diag_buf));
    if (status != NOVA_EXT_OK) {
        record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
        return status;
    }

    /* Duplicate plugin_id check BEFORE touching disk, validator, or OS loader. */
    if (ext.plugin_id_len > 0u) {
        const NovaExtensionSlot* exclude = pending_upgrade != 0u ? owner_slot : NULL;
        if (find_tracked_by_plugin_id(ext.plugin_id, ext.plugin_id_len, exclude) != NULL) {
            snprintf(diag_buf, sizeof(diag_buf), "duplicate plugin_id '%s' is already loaded",
                     ext.plugin_id);
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            return NOVA_EXT_ERR_ALREADY_EXISTS;
        }
    }

    need_tracking = (ext.plugin_id_len > 0u || owner_slot != NULL) ? 1 : 0;
    if (need_tracking) {
        track_slot = find_free_tracked_slot();
        if (track_slot == NULL) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "dynamic plugin registry capacity exceeded");
            return NOVA_EXT_ERR_OUT_OF_CAPACITY;
        }
    }

    /* Built-in SHA-256 verification BEFORE validate_pre_load and OS load. */
    if (ext.has_sha256 != 0u) {
        uint8_t actual_sha256[32];
        status = compute_file_sha256_bytes(path_buf, path_len, actual_sha256, diag_buf,
                                           (uint32_t)sizeof(diag_buf));
        if (status != NOVA_EXT_OK) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            return status;
        }
        if (!ct_equal_32(actual_sha256, ext.expected_sha256_bytes)) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "plugin SHA-256 digest mismatch");
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }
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
        wchar_t wpath[NOVA_DYNAMIC_PATH_CAPACITY];
        wchar_t wfull[NOVA_DYNAMIC_PATH_CAPACITY];
        const wchar_t* load_wpath;
        WIN32_FILE_ATTRIBUTE_DATA fad;
        HMODULE mod;
        DWORD old_err_mode = 0u;
        int is_abs;

        status = utf8_to_wide_bounded(path_buf, path_len, wpath, diag_buf, (uint32_t)sizeof(diag_buf));
        if (status != NOVA_EXT_OK) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            return status;
        }

        /* Verify the target file exists and is non-empty BEFORE LoadLibraryW so Win32 never
         * falls back to System32/PATH search hijacking for missing relative filenames. */
        SetLastError(0u);
        if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) {
            DWORD err = GetLastError();
            char win_err[192];
            format_win32_error(err, win_err, (uint32_t)sizeof(win_err));
            snprintf(diag_buf, sizeof(diag_buf), "plugin file unavailable (%s)", win_err);
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ||
                err == ERROR_INVALID_DRIVE) {
                return NOVA_EXT_ERR_NOT_FOUND;
            }
            return NOVA_EXT_ERR_LOAD_FAILED;
        }
        if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "dynamic plugin path points to a directory");
            return NOVA_EXT_ERR_LOAD_FAILED;
        }
        if (fad.nFileSizeHigh == 0u && fad.nFileSizeLow == 0u) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "dynamic plugin file is empty or truncated (0 bytes)");
            return NOVA_EXT_ERR_LOAD_FAILED;
        }

        is_abs = is_path_sep(path_buf[0]) ||
                 (path_len >= 2u && is_ascii_alpha(path_buf[0]) && path_buf[1] == ':');
        if (!is_abs) {
            DWORD full_len = GetFullPathNameW(wpath, NOVA_DYNAMIC_PATH_CAPACITY, wfull, NULL);
            if (full_len == 0u || full_len >= NOVA_DYNAMIC_PATH_CAPACITY) {
                record_diag(out_library, out_diagnostic, diagnostic_capacity,
                            "failed resolving full path for relative dynamic plugin");
                return NOVA_EXT_ERR_LOAD_FAILED;
            }
            load_wpath = wfull;
        } else {
            load_wpath = wpath;
        }

#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0601)
        (void)SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old_err_mode);
#else
        old_err_mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif
        SetLastError(0u);
        mod = LoadLibraryW(load_wpath);
        {
            DWORD err = mod == NULL ? GetLastError() : 0u;
#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0601)
            (void)SetThreadErrorMode(old_err_mode, NULL);
#else
            (void)SetErrorMode(old_err_mode);
#endif
            if (mod == NULL) {
                char win_err[192];
                format_win32_error(err, win_err, (uint32_t)sizeof(win_err));
                snprintf(diag_buf, sizeof(diag_buf), "LoadLibraryW failed (%s)", win_err);
                record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
                if (err == ERROR_MOD_NOT_FOUND || err == ERROR_FILE_NOT_FOUND ||
                    err == ERROR_PATH_NOT_FOUND) {
                    return NOVA_EXT_ERR_NOT_FOUND;
                }
                return NOVA_EXT_ERR_LOAD_FAILED;
            }
        }

        out_library->magic = NOVA_DYNAMIC_LIBRARY_MAGIC;
        out_library->os_handle = (void*)mod;
        memcpy(out_library->path, path_buf, (size_t)path_len + 1u);
        out_library->diagnostic[0] = '\0';
        g_active_dynamic_handles += 1u;
    }
#elif defined(NOVA_DYNAMIC_LOADER_BACKEND_POSIX)
    {
        struct stat st;
        char dl_path[NOVA_DYNAMIC_PATH_CAPACITY + 2u];
        const char* load_path = path_buf;
        void* handle;

        if (stat(path_buf, &st) != 0) {
            if (errno == ENOENT || errno == ENOTDIR) {
                record_diag(out_library, out_diagnostic, diagnostic_capacity,
                            "dynamic plugin file not found");
                return NOVA_EXT_ERR_NOT_FOUND;
            }
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "failed accessing dynamic plugin file");
            return NOVA_EXT_ERR_LOAD_FAILED;
        }
        if (!S_ISREG(st.st_mode)) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "dynamic plugin path is not a regular file");
            return NOVA_EXT_ERR_LOAD_FAILED;
        }
        if (st.st_size <= 0) {
            record_diag(out_library, out_diagnostic, diagnostic_capacity,
                        "dynamic plugin file is empty or truncated (0 bytes)");
            return NOVA_EXT_ERR_LOAD_FAILED;
        }

        /* Prepend "./" when no slash is present so dlopen never searches LD_LIBRARY_PATH. */
        if (strchr(path_buf, '/') == NULL) {
            dl_path[0] = '.';
            dl_path[1] = '/';
            memcpy(dl_path + 2u, path_buf, (size_t)path_len + 1u);
            load_path = dl_path;
        }

        (void)dlerror();
        handle = dlopen(load_path, RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            const char* err = dlerror();
            snprintf(diag_buf, sizeof(diag_buf), "dlopen failed: %s",
                     err != NULL ? err : "unknown dlopen error");
            record_diag(out_library, out_diagnostic, diagnostic_capacity, diag_buf);
            return NOVA_EXT_ERR_LOAD_FAILED;
        }

        out_library->magic = NOVA_DYNAMIC_LIBRARY_MAGIC;
        out_library->os_handle = handle;
        memcpy(out_library->path, path_buf, (size_t)path_len + 1u);
        out_library->diagnostic[0] = '\0';
        g_active_dynamic_handles += 1u;
    }
#endif

    if (track_slot != NULL) {
        memset(track_slot, 0, sizeof(*track_slot));
        track_slot->in_use = 1u;
        track_slot->pending_upgrade = pending_upgrade;
        track_slot->retired = 0u;
        track_slot->library = out_library;
        track_slot->os_handle = out_library->os_handle;
        track_slot->slot = owner_slot;
        if (ext.plugin_id_len > 0u) {
            memcpy(track_slot->plugin_id, ext.plugin_id, (size_t)ext.plugin_id_len + 1u);
            track_slot->plugin_id_len = ext.plugin_id_len;
        }
        if (plugin_identity != NULL) {
            track_slot->identity = *plugin_identity;
            track_slot->has_identity = 1u;
        }
        if (ext.has_plugin_version != 0u) {
            track_slot->plugin_version = ext.plugin_version;
            track_slot->has_version = 1u;
        }
    }

    copy_diag(out_diagnostic, diagnostic_capacity, "");
    return NOVA_EXT_OK;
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

#endif /* !NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED */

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

uint32_t NovaDynamicPlugin_IsPluginIdLoaded(const char* plugin_id, uint32_t plugin_id_len) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)plugin_id;
    (void)plugin_id_len;
    return 0u;
#else
    size_t len = 0u;
    NovaTrackedDynamicPlugin* entry;
    if (plugin_id == NULL) {
        return 0u;
    }
    if (bounded_str_len(plugin_id, plugin_id_len, (size_t)NOVA_EXT_MAX_PLUGIN_ID + 1u, &len) !=
            NOVA_EXT_OK ||
        len == 0u) {
        return 0u;
    }
    entry = find_tracked_by_plugin_id(plugin_id, (uint32_t)len, NULL);
    return (entry != NULL && entry->pending_upgrade == 0u) ? 1u : 0u;
#endif
}

int32_t NovaDynamicPlugin_ComputeFileSha256(const char* path, char out_hex[65],
                                            char* out_diagnostic, uint32_t diagnostic_capacity) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)path;
    if (out_hex != NULL) {
        out_hex[0] = '\0';
    }
    copy_diag(out_diagnostic, diagnostic_capacity,
              "file SHA-256 computation is unsupported on static/WASM targets");
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    static const char k_hex[] = "0123456789abcdef";
    size_t path_len = 0u;
    uint8_t digest[32];
    int32_t status;
    uint32_t i;

    if (out_hex == NULL) {
        copy_diag(out_diagnostic, diagnostic_capacity, "out_hex buffer is null");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    out_hex[0] = '\0';
    status = validate_path_core(path, 0u, 0u, 0u, &path_len, out_diagnostic, diagnostic_capacity);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    status = compute_file_sha256_bytes(path, (uint32_t)path_len, digest, out_diagnostic,
                                       diagnostic_capacity);
    if (status != NOVA_EXT_OK) {
        return status;
    }
    for (i = 0u; i < 32u; ++i) {
        out_hex[i * 2u] = k_hex[(digest[i] >> 4) & 0x0Fu];
        out_hex[i * 2u + 1u] = k_hex[digest[i] & 0x0Fu];
    }
    out_hex[64] = '\0';
    copy_diag(out_diagnostic, diagnostic_capacity, "");
    return NOVA_EXT_OK;
#endif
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
    return open_internal(spec, out_library, NULL, 0u, NULL, out_diagnostic, diagnostic_capacity);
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

    unregister_tracked_library(library);
    if (g_active_dynamic_handles > 0u) {
        g_active_dynamic_handles -= 1u;
    }
    library->os_handle = NULL;
    library->magic = 0u;
    library->reserved0 = 0u;
    library->path[0] = '\0';
    library->diagnostic[0] = '\0';
    return NOVA_EXT_OK;
#endif
}

int32_t NovaDynamicPlugin_LoadIntoHost(NovaExtensionHost* host, NovaExtensionInitInfo* info,
                                       const NovaExtensionHostProfile* host_profile,
                                       const NovaPluginContract* plugin_contract,
                                       const NovaDynamicPluginSpec* spec,
                                       NovaDynamicLibrary* out_library,
                                       NovaNegotiationResult* out_negotiation) {
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)host;
    (void)info;
    (void)host_profile;
    (void)plugin_contract;
    (void)spec;
    if (out_library != NULL) {
        memset(out_library, 0, sizeof(*out_library));
        copy_diag(out_library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin loading is unsupported on static/WASM targets");
    }
    if (out_negotiation != NULL) {
        memset(out_negotiation, 0, sizeof(*out_negotiation));
        out_negotiation->status = NOVA_EXT_ERR_UNSUPPORTED;
        copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin loading is unsupported on static/WASM targets");
    }
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    char open_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaNegotiationResult pre_neg;
    NovaExtensionEntryFn entry = NULL;
    int32_t status;

    memset(&pre_neg, 0, sizeof(pre_neg));
    if (out_negotiation != NULL) {
        memset(out_negotiation, 0, sizeof(*out_negotiation));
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
    if (host->magic != NOVA_EXT_HOST_MAGIC) {
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_INVALID_ARGUMENT;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "invalid uninitialized extension host");
        }
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (out_library->magic == NOVA_DYNAMIC_LIBRARY_MAGIC && out_library->os_handle != NULL) {
        record_diag(out_library,
                    out_negotiation != NULL ? out_negotiation->diagnostic : NULL,
                    out_negotiation != NULL ? NOVA_EXT_DIAGNOSTIC_CAPACITY : 0u,
                    "dynamic library handle is already open");
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_INVALID_STATE;
        }
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    if (info->struct_size < NOVA_EXT_INIT_INFO_REQUIRED_SIZE) {
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_SHORT_STRUCT;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                      "init_info struct_size is shorter than required prefix");
        }
        return NOVA_EXT_ERR_SHORT_STRUCT;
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

    /* Negotiate contract BEFORE opening OS library so incompatible ABI/capabilities never run DllMain/ctors. */
    status = NovaExtension_NegotiateContract(host_profile, plugin_contract, &pre_neg);
    if (status != NOVA_EXT_OK) {
        copy_diag(out_library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, pre_neg.diagnostic);
        if (out_negotiation != NULL) {
            *out_negotiation = pre_neg;
        }
        return status;
    }
    if (pre_neg.negotiated_abi.major != NOVA_EXT_ABI_MAJOR) {
        pre_neg.status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        snprintf(pre_neg.diagnostic, sizeof(pre_neg.diagnostic),
                 "runtime host only supports ABI major %u (requested %u)",
                 (unsigned)NOVA_EXT_ABI_MAJOR, (unsigned)pre_neg.negotiated_abi.major);
        copy_diag(out_library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, pre_neg.diagnostic);
        if (out_negotiation != NULL) {
            *out_negotiation = pre_neg;
        }
        return NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
    }

    memset(open_diag, 0, sizeof(open_diag));
    status = open_internal(spec, out_library, NULL, 0u, NULL, open_diag, (uint32_t)sizeof(open_diag));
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
        copy_diag(fail_diag, (uint32_t)sizeof(fail_diag),
                  (detail != NULL && detail[0] != '\0') ? detail : "plugin entry initialization failed");
        (void)NovaDynamicPlugin_Close(out_library);
        copy_diag(out_library->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, fail_diag);
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, fail_diag);
        }
        return status;
    }

    return NOVA_EXT_OK;
#endif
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
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)host_profile;
    (void)host_identity;
    (void)plugin_contract;
    (void)spec;
    (void)plugin_identity;
    (void)initial_states;
    (void)initial_state_count;
    (void)baseline;
    if (slot != NULL) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin loading is unsupported on static/WASM targets");
    }
    if (out_negotiation != NULL) {
        memset(out_negotiation, 0, sizeof(*out_negotiation));
        out_negotiation->status = NOVA_EXT_ERR_UNSUPPORTED;
        copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin loading is unsupported on static/WASM targets");
    }
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    NovaNegotiationResult local_neg;
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    char open_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    const char* id_err;
    NovaDynamicLibrary* lib;
    NovaExtensionEntryFn entry = NULL;
    NovaExtensionImage image;
    int32_t status;

    memset(&local_neg, 0, sizeof(local_neg));
    if (out_negotiation != NULL) {
        memset(out_negotiation, 0, sizeof(*out_negotiation));
    }
    if (slot == NULL || host_profile == NULL || host_identity == NULL || plugin_contract == NULL ||
        spec == NULL || plugin_identity == NULL ||
        (initial_state_count != 0u && initial_states == NULL)) {
        local_neg.status = NOVA_EXT_ERR_INVALID_ARGUMENT;
        copy_diag(local_neg.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "missing required argument for dynamic slot load");
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (slot->active != NULL || slot->candidate != NULL || slot->retired != NULL ||
        slot->stopped != 0u || slot->revision == UINT64_MAX) {
        local_neg.status = NOVA_EXT_ERR_INVALID_STATE;
        copy_diag(local_neg.diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "slot must be empty and idle before dynamic initial load (use UpgradeInHost for live replacement)");
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, local_neg.diagnostic);
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_INVALID_STATE;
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

    /* Validate identity BEFORE opening OS library so mismatched binaries never run DllMain/ctors. */
    id_err = identity_compat_error(host_identity, plugin_identity);
    if (id_err != NULL) {
        local_neg.status = NOVA_EXT_ERR_ABI_MISMATCH;
        snprintf(local_neg.diagnostic, sizeof(local_neg.diagnostic), "incompatible %s", id_err);
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, local_neg.diagnostic);
        if (out_negotiation != NULL) {
            *out_negotiation = local_neg;
        }
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }
    if (out_negotiation != NULL) {
        *out_negotiation = local_neg;
    }

    lib = (NovaDynamicLibrary*)calloc(1u, sizeof(*lib));
    if (lib == NULL) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "out of memory allocating dynamic library state");
        if (out_negotiation != NULL) {
            out_negotiation->status = NOVA_EXT_ERR_OUT_OF_MEMORY;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, slot->diagnostic);
        }
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }

    memset(open_diag, 0, sizeof(open_diag));
    status = open_internal(spec, lib, slot, 0u, plugin_identity, open_diag, (uint32_t)sizeof(open_diag));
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
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, slot->diagnostic);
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
        if (out_negotiation != NULL) {
            out_negotiation->status = status;
            copy_diag(out_negotiation->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, slot->diagnostic);
        }
        return status;
    }

    return NOVA_EXT_OK;
#endif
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
#if defined(NOVA_DYNAMIC_LOADER_BACKEND_UNSUPPORTED)
    (void)host_profile;
    (void)host_identity;
    (void)candidate_contract;
    (void)candidate_spec;
    (void)candidate_identity;
    (void)baseline;
    (void)export_state;
    (void)import_state;
    (void)migration_user_data;
    if (slot != NULL) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin upgrade is unsupported on static/WASM targets");
    }
    if (out_result != NULL) {
        memset(out_result, 0, sizeof(*out_result));
        out_result->status = NOVA_EXT_ERR_UNSUPPORTED;
        out_result->cause_status = NOVA_EXT_ERR_UNSUPPORTED;
        out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
        out_result->rolled_back = 1u;
        copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "dynamic native plugin upgrade is unsupported on static/WASM targets");
    }
    return NOVA_EXT_ERR_UNSUPPORTED;
#else
    char sym_buf[NOVA_DYNAMIC_SYMBOL_CAPACITY];
    char open_diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    char inherited_id[NOVA_EXT_MAX_PLUGIN_ID + 1u];
    uint32_t inherited_id_len = 0u;
    NovaNegotiationResult pre_neg;
    NovaSpecExt cand_ext;
    NovaTrackedDynamicPlugin* active_track;
    const char* id_err;
    NovaDynamicLibrary* lib;
    NovaExtensionEntryFn entry = NULL;
    NovaExtensionImage candidate_image;
    NovaUpgradeRequest req;
    int32_t status;

    inherited_id[0] = '\0';
    if (out_result != NULL) {
        memset(out_result, 0, sizeof(*out_result));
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
    if (slot->active == NULL || slot->candidate != NULL || slot->retired != NULL ||
        slot->stopped != 0u || slot->revision == UINT64_MAX) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "slot is not in an idle active state for upgrade");
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_INVALID_STATE;
            out_result->cause_status = NOVA_EXT_ERR_INVALID_STATE;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, slot->diagnostic);
        }
        return NOVA_EXT_ERR_INVALID_STATE;
    }

    memset(open_diag, 0, sizeof(open_diag));
    status = parse_spec_ext(candidate_spec, &cand_ext, open_diag, (uint32_t)sizeof(open_diag));
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        }
        return status;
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

    /* Fail closed on contract & ABI major incompatibility BEFORE opening the candidate OS library. */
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
    if (pre_neg.negotiated_abi.major != NOVA_EXT_ABI_MAJOR) {
        pre_neg.status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
        snprintf(pre_neg.diagnostic, sizeof(pre_neg.diagnostic),
                 "runtime host only supports ABI major %u", (unsigned)NOVA_EXT_ABI_MAJOR);
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, pre_neg.diagnostic);
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
            out_result->cause_status = NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, pre_neg.diagnostic);
        }
        return NOVA_EXT_ERR_ABI_MAJOR_MISMATCH;
    }

    /* Fail closed on identity mismatch BEFORE opening the candidate OS library. */
    id_err = identity_compat_error(host_identity, candidate_identity);
    if (id_err != NULL) {
        snprintf(open_diag, sizeof(open_diag), "incompatible %s", id_err);
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_ABI_MISMATCH;
            out_result->cause_status = NOVA_EXT_ERR_ABI_MISMATCH;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        }
        return NOVA_EXT_ERR_ABI_MISMATCH;
    }

    /* Fail closed on version downgrade BEFORE opening the candidate OS library. */
    active_track = find_active_tracked_slot(slot);
    if (active_track != NULL) {
        if (active_track->plugin_id_len > 0u) {
            memcpy(inherited_id, active_track->plugin_id, (size_t)active_track->plugin_id_len + 1u);
            inherited_id_len = active_track->plugin_id_len;
        }
        if ((cand_ext.flags & NOVA_DYNAMIC_FLAG_ALLOW_DOWNGRADE) == 0u) {
            if (active_track->has_identity != 0u &&
                is_identity_downgrade(&active_track->identity, candidate_identity)) {
                snprintf(open_diag, sizeof(open_diag),
                         "plugin version downgrade rejected: active identity %u.%u (schema %u) -> candidate %u.%u (schema %u)",
                         (unsigned)active_track->identity.major,
                         (unsigned)active_track->identity.minor,
                         (unsigned)active_track->identity.schema_version,
                         (unsigned)candidate_identity->major, (unsigned)candidate_identity->minor,
                         (unsigned)candidate_identity->schema_version);
                copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
                if (out_result != NULL) {
                    out_result->status = NOVA_EXT_ERR_VERSION_DOWNGRADE;
                    out_result->cause_status = NOVA_EXT_ERR_VERSION_DOWNGRADE;
                    out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
                    out_result->rolled_back = 1u;
                    out_result->negotiation = pre_neg;
                    copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
                }
                return NOVA_EXT_ERR_VERSION_DOWNGRADE;
            }
            if (active_track->has_version != 0u && cand_ext.has_plugin_version != 0u &&
                is_abi_version_downgrade(active_track->plugin_version, cand_ext.plugin_version)) {
                snprintf(open_diag, sizeof(open_diag),
                         "plugin version downgrade rejected: active %u.%u -> candidate %u.%u",
                         (unsigned)active_track->plugin_version.major,
                         (unsigned)active_track->plugin_version.minor,
                         (unsigned)cand_ext.plugin_version.major,
                         (unsigned)cand_ext.plugin_version.minor);
                copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
                if (out_result != NULL) {
                    out_result->status = NOVA_EXT_ERR_VERSION_DOWNGRADE;
                    out_result->cause_status = NOVA_EXT_ERR_VERSION_DOWNGRADE;
                    out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
                    out_result->rolled_back = 1u;
                    out_result->negotiation = pre_neg;
                    copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
                }
                return NOVA_EXT_ERR_VERSION_DOWNGRADE;
            }
        }
    }

    /* Fail closed on duplicate plugin_id owned by a DIFFERENT slot/host BEFORE opening candidate. */
    if (cand_ext.plugin_id_len > 0u &&
        find_tracked_by_plugin_id(cand_ext.plugin_id, cand_ext.plugin_id_len, slot) != NULL) {
        snprintf(open_diag, sizeof(open_diag),
                 "duplicate plugin_id '%s' is already loaded in another slot or host",
                 cand_ext.plugin_id);
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        if (out_result != NULL) {
            out_result->status = NOVA_EXT_ERR_ALREADY_EXISTS;
            out_result->cause_status = NOVA_EXT_ERR_ALREADY_EXISTS;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        }
        return NOVA_EXT_ERR_ALREADY_EXISTS;
    }

    /* Check drainability BEFORE opening candidate OS library so active leases never load v2. */
    status = NovaExtension_Stop(slot);
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "failed to stop slot admission for upgrade");
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, slot->diagnostic);
        }
        return status;
    }
    status = NovaExtension_Drain(slot);
    slot->stopped = 0u;
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY,
                  "active leases prevent upgrade drain; v1 resumed");
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
            copy_diag(out_result->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, slot->diagnostic);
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

    memset(open_diag, 0, sizeof(open_diag));
    status = open_internal(candidate_spec, lib, slot, 1u, candidate_identity, open_diag,
                           (uint32_t)sizeof(open_diag));
    if (status != NOVA_EXT_OK) {
        copy_diag(slot->diagnostic, NOVA_EXT_DIAGNOSTIC_CAPACITY, open_diag);
        if (out_result != NULL) {
            out_result->status = status;
            out_result->cause_status = status;
            out_result->final_phase = NOVA_UPGRADE_PHASE_ROLLED_BACK;
            out_result->rolled_back = 1u;
            out_result->negotiation = pre_neg;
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
            out_result->negotiation = pre_neg;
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
     * (e.g., export failed or duplicate active entry pointer), close the candidate
     * OS library immediately so zero handles leak. If ExecuteUpgrade DID take
     * ownership, it already released candidate on rollback/failure OR released the
     * old active library after commit. */
    if (candidate_image.library != NULL) {
        (void)NovaDynamicPlugin_Close(lib);
        free(lib);
    } else if (status == NOVA_EXT_OK) {
        uint32_t i;
        NovaTrackedDynamicPlugin* cand_track = find_tracked_by_library(lib);
        for (i = 0u; i < NOVA_DYNAMIC_MAX_TRACKED_PLUGINS; ++i) {
            NovaTrackedDynamicPlugin* e = &g_tracked_plugins[i];
            if (e->in_use && e->slot == slot && e->library != lib) {
                e->retired = 1u;
            }
        }
        if (cand_track != NULL) {
            cand_track->pending_upgrade = 0u;
            if (cand_track->plugin_id_len == 0u && inherited_id_len > 0u) {
                memcpy(cand_track->plugin_id, inherited_id, (size_t)inherited_id_len + 1u);
                cand_track->plugin_id_len = inherited_id_len;
            }
        }
    }
    return status;
#endif
}
