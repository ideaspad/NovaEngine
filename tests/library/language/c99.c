#include <nova/language.h>

#include <stdint.h>
#include <string.h>

/* Only the installed C surface is visible in this translation unit. */
static int BindRejected(const NovaLangApi* expected, const uint32_t* words, uint32_t count, uint32_t index) {
    const NovaLangApi* api = expected;
    uint32_t bad = ~index;
    NovaLangBindFn bind = &NovaLangBind;
    return bind(words, count, &api, &bad) != NOVA_LANG_OK && api == NULL && bad == index;
}

static int CheckBatch(const NovaLangApi* api, const NovaLangScope* scope) {
    uint32_t source[] = {7, 2, 9, 3};
    uint32_t output[6];
    uint32_t guard[6];
    NovaLangResult result = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
    NovaLangBatch batch = {NOVA_LANG_VERSION, sizeof(NovaLangBatch), scope->id, scope->generation,
                           2, 8, sizeof(source), 8, source, output + 1};
    memset(output, 0xa5, sizeof(output));
    memset(guard, 0xa5, sizeof(guard));
    /* The stale final record takes precedence over the short output. */
    if (api->batch(scope, &batch, &result) != NOVA_LANG_STALE || result.status != NOVA_LANG_STALE ||
        result.requiredBytes || result.writtenCount || memcmp(guard, output, sizeof(guard))) {
        return __LINE__;
    }
    source[3] = 4;
    if (api->batch(scope, &batch, &result) != NOVA_LANG_CAPACITY || result.status != NOVA_LANG_CAPACITY ||
        result.requiredBytes != sizeof(source) || result.writtenCount || memcmp(guard, output, sizeof(guard))) {
        return __LINE__;
    }
    batch.capacityBytes = result.requiredBytes;
    memcpy(guard + 1, source, sizeof(source));
    if (api->batch(scope, &batch, &result) != NOVA_LANG_OK || result.status != NOVA_LANG_OK ||
        result.requiredBytes != sizeof(source) || result.writtenCount != 2 || memcmp(guard, output, sizeof(guard))) {
        return __LINE__;
    }
    return 0;
}

static int CheckText(const NovaLangApi* api, const NovaLangScope* scope) {
    uint8_t source[] = {0x41, 0x00, 0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x98, 0x80};
    uint8_t output[sizeof(source) + 2];
    uint8_t guard[sizeof(output)];
    NovaLangTextResult result = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
    NovaLangText text = {NOVA_LANG_VERSION, sizeof(NovaLangText), scope->id, scope->generation,
                         sizeof(source), sizeof(source), sizeof(source) - 1, 0, source, output + 1};
    memset(output, 0xa5, sizeof(output));
    memset(guard, 0xa5, sizeof(guard));
    source[8] = 0xff;
    if (api->copyUtf8(scope, &text, &result) != NOVA_LANG_INVALID_UTF8 || result.status != NOVA_LANG_INVALID_UTF8 ||
        result.requiredBytes || result.writtenBytes || memcmp(guard, output, sizeof(guard))) {
        return __LINE__;
    }
    source[8] = 0x80;
    if (api->copyUtf8(scope, &text, &result) != NOVA_LANG_CAPACITY || result.status != NOVA_LANG_CAPACITY ||
        result.requiredBytes != sizeof(source) || result.writtenBytes || memcmp(guard, output, sizeof(guard))) {
        return __LINE__;
    }
    text.capacityBytes = result.requiredBytes;
    memcpy(guard + 1, source, sizeof(source));
    if (api->copyUtf8(scope, &text, &result) != NOVA_LANG_OK || result.status != NOVA_LANG_OK ||
        result.requiredBytes != sizeof(source) || result.writtenBytes != sizeof(source) ||
        memcmp(guard, output, sizeof(guard))) {
        return __LINE__;
    }
    return 0;
}

int NovaLanguageCheckC99(const NovaLangApi* expected, const NovaLangScope* scope) {
    uint32_t storage[NOVA_LANG_WORD_COUNT + 2];
    uint32_t* words = storage + 1;
    const uint32_t count = NOVA_LANG_WORD_COUNT;
    const NovaLangApi* api = NULL;
    uint32_t bad = 0;
    uint32_t i;
    int failure;
    if (!scope || !expected || NovaLangLayout(NULL, 0) != count) {
        return __LINE__;
    }
    memset(storage, 0xa5, sizeof(storage));
    if (NovaLangLayout(words, count - 1) != count) {
        return __LINE__;
    }
    for (i = 0; i < count + 2; ++i) {
        if (storage[i] != UINT32_C(0xa5a5a5a5)) {
            return __LINE__;
        }
    }
    if (NovaLangLayout(words, count) != count || storage[0] != UINT32_C(0xa5a5a5a5) ||
        storage[count + 1] != UINT32_C(0xa5a5a5a5)) {
        return __LINE__;
    }
    if (!BindRejected(expected, NULL, count, UINT32_MAX) ||
        !BindRejected(expected, words, count - 1, UINT32_MAX) ||
        !BindRejected(expected, words, count + 1, UINT32_MAX)) {
        return __LINE__;
    }
    /* Only mutate negotiation data. Never call through a mismatched table. */
    for (i = 0; i < count; ++i) {
        words[i] ^= 1u;
        if (!BindRejected(expected, words, count, i)) {
            return __LINE__;
        }
        words[i] ^= 1u;
        api = NULL;
        bad = 0;
        if (NovaLangBind(words, count, &api, &bad) != NOVA_LANG_OK || bad != UINT32_MAX || api != expected) {
            return __LINE__;
        }
    }
    if (!api || api->version != NOVA_LANG_VERSION || api->bytes != sizeof(*api) || !api->batch || !api->copyUtf8) {
        return __LINE__;
    }
    failure = CheckBatch(api, scope);
    return failure ? failure : CheckText(api, scope);
}
