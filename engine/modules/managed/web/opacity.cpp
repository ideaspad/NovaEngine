#include <nova/language.h>

// Preserve the SDK's float calli signature in Mono's generated interpreter dispatch table.
extern "C" uint32_t NOVA_LANG_CALL NovaWebOpacity(const NovaLangScope* scope, const NovaLangHaloToken* token,
                                                  float value, NovaLangHaloResult* result) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    const uint32_t count = NovaLangLayout(words, NOVA_LANG_WORD_COUNT);
    const NovaLangApi* api = nullptr;
    uint32_t badWord = UINT32_MAX;
    if (NovaLangBind(words, count, &api, &badWord) != NOVA_LANG_OK || !api || !api->haloSetOpacity) {
        return NOVA_LANG_INCOMPATIBLE;
    }
    return api->haloSetOpacity(scope, token, value, result);
}
