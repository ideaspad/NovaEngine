#include "sust03_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define REC06_OK_MAGIC UINT64_C(0x52454330364F4B31)
#define REC06_OK_DOMAIN 106u

typedef struct Rec06Runtime {
    void* token;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
} Rec06Runtime;

typedef struct Rec06State {
    uint64_t magic;
    int64_t score;
} Rec06State;

static Rec06Runtime g_rec06_rt;
static NovaLanguageTableV1 g_rec06_table;

static int name_eq(const char* a, uint32_t len, const char* b) {
    size_t blen = strlen(b);
    return (a != NULL && len == (uint32_t)blen && memcmp(a, b, blen) == 0) ? 1 : 0;
}

static void* rec06_create(void* user_data) {
    Rec06Runtime* rt = (Rec06Runtime*)user_data;
    void* mem = NULL;
    Rec06State* st;
    if (rt == NULL || rt->alloc_fn == NULL || rt->token == NULL) {
        return NULL;
    }
    if (rt->alloc_fn(rt->token, REC06_OK_DOMAIN, (uint32_t)sizeof(Rec06State), 8u, &mem) != NOVA_EXT_OK ||
        mem == NULL) {
        return NULL;
    }
    st = (Rec06State*)mem;
    st->magic = REC06_OK_MAGIC;
    st->score = 7;
    return st;
}

static void rec06_destroy(void* instance, void* user_data) {
    Rec06Runtime* rt = (Rec06Runtime*)user_data;
    Rec06State* st = (Rec06State*)instance;
    if (rt == NULL || rt->free_fn == NULL || st == NULL || st->magic != REC06_OK_MAGIC) {
        return;
    }
    st->magic = 0;
    (void)rt->free_fn(rt->token, REC06_OK_DOMAIN, instance);
}

static int32_t rec06_call(void* instance, void* user_data, const char* method_name, uint32_t method_len,
                          const NovaValue* args, uint32_t arg_count, NovaValue* out_result) {
    Rec06State* st = (Rec06State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != REC06_OK_MAGIC || method_name == NULL || out_result == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(method_name, method_len, "add_score")) {
        if (arg_count != 1u || args == NULL || args[0].kind != NOVA_VALUE_KIND_INT64) {
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        st->score = (int64_t)((uint64_t)st->score + (uint64_t)args[0].int_value);
        memset(out_result, 0, sizeof(*out_result));
        out_result->kind = NOVA_VALUE_KIND_INT64;
        out_result->int_value = st->score;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t rec06_get(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                         NovaValue* out_value) {
    Rec06State* st = (Rec06State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != REC06_OK_MAGIC || property_name == NULL || out_value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score")) {
        memset(out_value, 0, sizeof(*out_value));
        out_value->kind = NOVA_VALUE_KIND_INT64;
        out_value->int_value = st->score;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_NOT_FOUND;
}

static int32_t rec06_set(void* instance, void* user_data, const char* property_name, uint32_t property_len,
                         const NovaValue* value) {
    Rec06State* st = (Rec06State*)instance;
    (void)user_data;
    if (st == NULL || st->magic != REC06_OK_MAGIC || property_name == NULL || value == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    if (name_eq(property_name, property_len, "score") && value->kind == NOVA_VALUE_KIND_INT64) {
        st->score = value->int_value;
        return NOVA_EXT_OK;
    }
    return NOVA_EXT_ERR_INVALID_ARGUMENT;
}

static int32_t rec06_snapshot(void* instance, void* user_data, uint8_t* out_bytes, uint32_t out_capacity,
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

static int32_t rec06_restore(void* instance, void* user_data, const uint8_t* bytes, uint32_t byte_count) {
    (void)instance;
    (void)user_data;
    (void)bytes;
    (void)byte_count;
    return NOVA_EXT_OK;
}

int32_t nova_sust03_rec06_ok_entry(const NovaExtensionInitInfo* init_info) {
    NovaLanguageRegisterFn reg_fn;
    NovaAllocFn alloc_fn;
    NovaFreeFn free_fn;
    if (init_info == NULL || init_info->get_proc_address == NULL || init_info->library_token == NULL) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    reg_fn = (NovaLanguageRegisterFn)init_info->get_proc_address("nova_language_register_v1");
    alloc_fn = (NovaAllocFn)init_info->get_proc_address("nova_alloc_v1");
    free_fn = (NovaFreeFn)init_info->get_proc_address("nova_free_v1");
    if (reg_fn == NULL || alloc_fn == NULL || free_fn == NULL) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    g_rec06_rt.token = init_info->library_token;
    g_rec06_rt.alloc_fn = alloc_fn;
    g_rec06_rt.free_fn = free_fn;

    memset(&g_rec06_table, 0, sizeof(g_rec06_table));
    g_rec06_table.struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    g_rec06_table.abi_major = NOVA_EXT_ABI_MAJOR;
    g_rec06_table.abi_minor = NOVA_EXT_ABI_MINOR;
    g_rec06_table.capabilities = NOVA_LANG_CAP_COMPILE_SOURCE;
    g_rec06_table.language_name = NOVA_SUST03_REC06_LANG_NAME;
    g_rec06_table.language_name_len = (uint32_t)(sizeof(NOVA_SUST03_REC06_LANG_NAME) - 1u);
    g_rec06_table.extension = "r6";
    g_rec06_table.extension_len = 2u;
    g_rec06_table.user_data = &g_rec06_rt;
    g_rec06_table.create = rec06_create;
    g_rec06_table.destroy = rec06_destroy;
    g_rec06_table.call = rec06_call;
    g_rec06_table.get = rec06_get;
    g_rec06_table.set = rec06_set;
    g_rec06_table.snapshot = rec06_snapshot;
    g_rec06_table.restore = rec06_restore;
    return reg_fn(init_info->library_token, &g_rec06_table);
}

#if defined(NOVA_SUST03_BUILD_DLL)
NOVA_SUST03_EXPORT int32_t nova_sust03_plugin_entry(const NovaExtensionInitInfo* init_info) {
    return nova_sust03_rec06_ok_entry(init_info);
}
#endif
