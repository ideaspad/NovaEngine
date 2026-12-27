#include <nova/language_host.hpp>

#include <stdio.h>

namespace {

struct State {
    NovaLangScope owner{};
    NovaLangHaloToken halo{};
    uint64_t lastSerial = 0;
    uint64_t command = 0;
    uint32_t delivered = 0;
    uint32_t settled = 0;
    uint32_t cancelled = 0;
    bool invalid = false;
};

// Single application, with no VM library linked. Keep the same C SDK and callbacks as the managed consumer.
State state{};
const NovaLangApi* api = nullptr;

bool Owns(uint32_t id, uint32_t generation, uint64_t registration) noexcept {
    return registration && state.owner.id == id && state.owner.generation == generation &&
           state.owner.registration == registration;
}

uint32_t NOVA_LANG_CALL Start(const NovaLangScope* owner) noexcept {
    if (!owner || !owner->registration || owner->frameId || state.owner.registration) {
        return NOVA_LANG_STALE;
    }
    state.owner = *owner;
    const NovaLangHaloDefinition initial{UINT64_MAX, UINT64_MAX, 1, 1.0f};
    NovaLangHaloResult result{};
    return api->haloCreate(owner, &initial, &state.halo, &result);
}

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest* ticket, uint64_t command) noexcept {
    if (!ticket || !Owns(ticket->id, ticket->generation, ticket->registration) || ticket->serial <= state.lastSerial ||
        state.command || state.delivered != state.settled) {
        return NOVA_LANG_STALE;
    }
    state.lastSerial = ticket->serial;
    state.command = command;
    ++state.delivered;
    return NOVA_LANG_OK;
}

void NOVA_LANG_CALL Settle(const NovaLangRequest* ticket, uint32_t status) noexcept {
    if (!ticket || !Owns(ticket->id, ticket->generation, ticket->registration) || !ticket->serial) {
        state.invalid = true;
    } else if (status == NOVA_LANG_CANCELLED && ticket->serial > state.lastSerial) {
        state.lastSerial = ticket->serial;
        ++state.cancelled;
    } else if (status == NOVA_LANG_OK && ticket->serial == state.lastSerial && state.delivered == state.settled + 1) {
        ++state.settled;
    } else {
        state.invalid = true;
    }
}

uint32_t NOVA_LANG_CALL Frame(const NovaLangScope* scope, uint64_t now, uint64_t elapsed) noexcept {
    if (!scope || !Owns(scope->id, scope->generation, scope->registration) || !scope->frameId || now < elapsed) {
        return NOVA_LANG_STALE;
    }
    if (state.invalid || state.delivered != state.settled || state.cancelled || state.settled + 1 != scope->frameId) {
        return NOVA_LANG_FAILED;
    }
    const uint64_t command = state.command;
    state.command = 0;
    NovaLangHaloResult result{};
    NovaLangHaloDefinition value{};
    if (api->haloRead(scope, &state.halo, &value, &result) != NOVA_LANG_OK) {
        return NOVA_LANG_FAILED;
    }
    if (command) {
        const float target = command == 8 ? 0.25f : (command == 9 ? 0.75f : 0.5f);
        const float before = value.opacity;
        if (api->haloSetOpacity(scope, &state.halo, target, &result) != NOVA_LANG_OK ||
            api->haloRead(scope, &state.halo, &value, &result) != NOVA_LANG_OK || value.opacity != before) {
            return NOVA_LANG_FAILED;
        }
        if (command != 8 && command != 9) {
            if (command == 63) {
                printf("INJECT frame=%llu generation=%u phase=after-stage\n", scope->frameId, scope->generation);
            }
            return NOVA_LANG_FAILED;
        }
        if (api->haloCommit(scope, &state.halo, &result) != NOVA_LANG_OK ||
            api->haloRead(scope, &state.halo, &value, &result) != NOVA_LANG_OK) {
            return NOVA_LANG_FAILED;
        }
    }
    printf("VIEW frame=%llu command=%llu opacity=%d\n", scope->frameId, command, static_cast<int>(value.opacity * 100));
    return NOVA_LANG_OK;
}

uint32_t NOVA_LANG_CALL Stop(const NovaLangScope* owner) noexcept {
    if (!owner || !Owns(owner->id, owner->generation, owner->registration) || owner->frameId) {
        return NOVA_LANG_STALE;
    }
    NovaLangHaloResult result{};
    if (state.halo.owner && api->haloDestroy(owner, &state.halo, &result) != NOVA_LANG_OK) {
        return NOVA_LANG_FAILED;
    }
    printf("DRAIN delivered=%u settled=%u cancelled=%u\n", state.delivered, state.settled, state.cancelled);
    const bool valid = !state.invalid && state.delivered == state.settled;
    state = {};
    return valid ? NOVA_LANG_OK : NOVA_LANG_FAILED;
}

} // namespace

bool BindNative(NovaLangGame& game) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t badWord = 0;
    if (NovaLangLayout(words, NOVA_LANG_WORD_COUNT) != NOVA_LANG_WORD_COUNT ||
        NovaLangBind(words, NOVA_LANG_WORD_COUNT, &api, &badWord) != NOVA_LANG_OK) {
        return false;
    }
    game = {NOVA_LANG_VERSION, sizeof(NovaLangGame), api, Start, Frame, Stop, Deliver, Settle};
    return true;
}
