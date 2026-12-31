#include "project.hpp"
#include <string.h>
extern "C" uint32_t NOVA_LANG_CALL NovaGameInput(const NovaLangScope*, uint32_t*, uint32_t);
extern "C" uint32_t NOVA_LANG_CALL NovaGameDraw(const NovaLangScope*, const uint32_t*, uint32_t);
namespace nova::project {
namespace {
uint32_t NOVA_LANG_CALL Lifecycle(const NovaLangScope* scope) noexcept {
    return scope && !scope->frameId && scope->registration ? NOVA_LANG_OK : NOVA_LANG_INVALID;
}
uint32_t NOVA_LANG_CALL Frame(const NovaLangScope* scope, uint64_t, uint64_t) noexcept {
    constexpr uint32_t version = 0x4e470002;
    uint32_t in[9 + 64 * 4]{version};
    const uint32_t read = NovaGameInput(scope, in, 9 + 64 * 4);
    if (read != NOVA_LANG_OK) {
        return read;
    }
    uint32_t out[13]{version, 0, 1};
    const float transform[]{in[1] * 0.5f, 0.f, in[1] * 0.25f, 0.f, in[2] * 0.5f, in[2] * 0.25f};
    memcpy(out + 3, transform, sizeof(transform));
    out[9] = 0xffffffffu;
    out[10] = out[12] = 1;
    return NovaGameDraw(scope, out, 13);
}
uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest*, uint64_t) noexcept { return NOVA_LANG_UNSUPPORTED; }
void NOVA_LANG_CALL Settle(const NovaLangRequest*, uint32_t) noexcept {}
}
bool BindNative(NovaLangGame& game) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t badWord = 0;
    const NovaLangApi* api = nullptr;
    if (NovaLangBind(words, NovaLangLayout(words, NOVA_LANG_WORD_COUNT), &api, &badWord) != NOVA_LANG_OK) {
        return false;
    }
    game = {NOVA_LANG_VERSION, sizeof(game), api, Lifecycle, Frame, Lifecycle, Deliver, Settle};
    return true;
}
}
