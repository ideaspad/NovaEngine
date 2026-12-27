#include <nova/language_host.hpp>

#include <string.h>

namespace {
constexpr uint64_t kBlade = 0xc300000000000012ull;

struct State {
    NovaLangScope owner{};
    NovaLangHaloToken halo{};
    NovaLangRequest request{};
    uint64_t value = 0;
    uint32_t settled = 0;
    bool delivered = false;
    bool invalid = false;
};

State state{};
const NovaLangApi* api = nullptr;

bool Owns(const NovaLangScope* scope) noexcept {
    return scope && scope->id == state.owner.id && scope->generation == state.owner.generation &&
           scope->registration == state.owner.registration && scope->registration;
}

bool Owns(const NovaLangRequest* ticket) noexcept {
    return ticket && ticket->id == state.owner.id && ticket->generation == state.owner.generation &&
           ticket->registration == state.owner.registration && ticket->serial && ticket->serial == state.request.serial;
}

uint32_t NOVA_LANG_CALL Start(const NovaLangScope* owner) noexcept {
    if (!owner || owner->frameId || !owner->registration || state.owner.registration) {
        return NOVA_LANG_FAILED;
    }
    state.owner = *owner;
    const NovaLangHaloDefinition source{kBlade, 7, 1, 1.0f};
    NovaLangHaloResult result{};
    return api->haloCreate(owner, &source, &state.halo, &result);
}

uint32_t NOVA_LANG_CALL Frame(const NovaLangScope* frame, uint64_t now, uint64_t elapsed) noexcept {
    if (!Owns(frame) || now < elapsed || state.invalid || state.request.serial || frame->frameId != state.settled + 1) {
        return NOVA_LANG_FAILED;
    }
    if (frame->frameId == 3) {
        return NOVA_LANG_OK;
    }
    const float target = frame->frameId == 1 ? 0.25f : 1.0f;
    NovaLangHaloResult result{};
    NovaLangHaloDefinition actual{};
    if (api->haloSetOpacity(frame, &state.halo, target, &result) != NOVA_LANG_OK ||
        api->haloSetOpacity(frame, &state.halo, 1.5f, &result) != NOVA_LANG_INVALID ||
        api->haloCommit(frame, &state.halo, &result) != NOVA_LANG_OK ||
        api->haloRead(frame, &state.halo, &actual, &result) != NOVA_LANG_OK || actual.opacity != target ||
        actual.textureGuid != kBlade || actual.hasLocalId != 1 || actual.localId != 7 ||
        api->beginRequest(frame, &state.request) != NOVA_LANG_OK) {
        return NOVA_LANG_FAILED;
    }
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(actual.opacity));
    memcpy(&bits, &actual.opacity, sizeof(bits));
    state.value = frame->frameId << 32 | bits;
    return api->postCompletion(&state.request, state.value);
}

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest* request, uint64_t value) noexcept {
    if (!Owns(request) || state.delivered || value != state.value) {
        return NOVA_LANG_FAILED;
    }
    state.delivered = true;
    return NOVA_LANG_OK;
}

void NOVA_LANG_CALL Settle(const NovaLangRequest* request, uint32_t status) noexcept {
    if (!Owns(request) || status != NOVA_LANG_OK || !state.delivered) {
        state.invalid = true;
    }
    ++state.settled;
    state.delivered = false;
    state.request = {};
}

uint32_t NOVA_LANG_CALL Stop(const NovaLangScope* owner) noexcept {
    if (!Owns(owner) || owner->frameId) {
        return NOVA_LANG_FAILED;
    }
    NovaLangHaloResult result{};
    if (state.halo.owner && api->haloDestroy(owner, &state.halo, &result) != NOVA_LANG_OK) {
        return NOVA_LANG_FAILED;
    }
    const bool ok = !state.invalid && state.settled == 2 && !state.request.serial;
    state = {};
    return ok ? NOVA_LANG_OK : NOVA_LANG_FAILED;
}
} // namespace

bool BindNative(NovaLangGame& game) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t badWord = 0;
    if (NovaLangLayout(words, NOVA_LANG_WORD_COUNT) != NOVA_LANG_WORD_COUNT ||
        NovaLangBind(words, NOVA_LANG_WORD_COUNT, &api, &badWord) != NOVA_LANG_OK) {
        return false;
    }
    game = {NOVA_LANG_VERSION, sizeof(game), api, Start, Frame, Stop, Deliver, Settle};
    return true;
}
