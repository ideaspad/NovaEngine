#include "project.h"
#include "project.hpp"

#include <string.h>

namespace nova::project {
namespace {

struct State {
    NovaLangScope owner{};
    NovaLangHaloToken halo{};
    NovaLangRequest request{};
    uint32_t desired = 0;
    uint64_t postedFrame = 0;
    bool delivered = false;
    bool invalid = false;
};

thread_local State state{};
thread_local const NovaLangApi* api = nullptr;

bool Owns(const NovaLangScope* scope) noexcept {
    return scope && scope->id == state.owner.id && scope->generation == state.owner.generation && scope->registration &&
           scope->registration == state.owner.registration;
}

bool Owns(const NovaLangRequest* request) noexcept {
    return request && request->id == state.owner.id && request->generation == state.owner.generation &&
           request->registration == state.owner.registration && request->serial &&
           request->serial == state.request.serial;
}

uint32_t NOVA_LANG_CALL Start(const NovaLangScope* scope) noexcept {
    if (!scope || !scope->registration || scope->frameId || state.owner.registration) {
        return NOVA_LANG_FAILED;
    }
    NovaLangHaloResult result{};
    const resources::Key blade = Texture();
    const NovaLangHaloDefinition source{blade.guid, blade.localId, blade.hasLocalId, 1.0f};
    const uint32_t status = api->haloCreate(scope, &source, &state.halo, &result);
    if (status == NOVA_LANG_OK) {
        state.owner = *scope;
    }
    return status;
}

void WritePair(uint32_t* output, uint64_t value) noexcept {
    output[0] = static_cast<uint32_t>(value);
    output[1] = static_cast<uint32_t>(value >> 32);
}

bool Measure(const NovaLangScope* scope, const NovaLangBatch& batch, NovaLangResult& transfer, uint64_t& ticks,
             uint32_t& calls) noexcept {
    uint64_t start = 0;
    uint64_t end = 0;
    if (!Clock(start)) {
        return false;
    }
    const uint32_t status = api->batch(scope, &batch, &transfer);
    const bool measured = Clock(end);
    ++calls;
    if (!measured || end < start || status != NOVA_LANG_OK || transfer.writtenCount != batch.count ||
        transfer.requiredBytes != batch.capacityBytes) {
        return false;
    }
    ticks = end - start;
    return true;
}

uint32_t NOVA_LANG_CALL Frame(const NovaLangScope* scope, uint64_t now, uint64_t elapsed) noexcept {
    if (!Owns(scope) || scope->frameId <= state.postedFrame || now < elapsed || state.request.serial || state.invalid) {
        return NOVA_LANG_STALE;
    }
    uint32_t input[NOVA_OUTFIT_INPUT]{NOVA_OUTFIT_VERSION};
    uint32_t status = NovaGameInput(scope, input, NOVA_OUTFIT_INPUT);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (input[4] > NOVA_OUTFIT_EDGES || input[1] > 1) {
        return NOVA_LANG_INVALID;
    }
    if (!state.postedFrame) {
        state.desired = input[1];
    }
    for (uint32_t i = 0; i < input[4]; ++i) {
        if (input[5 + i] == 0 || input[5 + i] == 0x102) {
            state.desired ^= 1;
        }
    }

    const uint32_t slots[]{0, scope->generation, 1, scope->generation};
    uint32_t output[4]{};
    uint32_t selected[2]{};
    const uint32_t* choice = slots + state.desired * 2;
    const NovaLangBatch empty{
        NOVA_LANG_VERSION, sizeof(NovaLangBatch), scope->id, scope->generation, 0, 8, 0, 0, nullptr, nullptr};
    const NovaLangBatch single{NOVA_LANG_VERSION, sizeof(NovaLangBatch), scope->id, scope->generation, 1, 8,
                               sizeof(selected),  sizeof(selected),      choice,    selected};
    const NovaLangBatch batch{NOVA_LANG_VERSION,
                              sizeof(NovaLangBatch),
                              scope->id,
                              scope->generation,
                              2,
                              8,
                              sizeof(slots),
                              sizeof(output),
                              slots,
                              output};
    uint32_t calls = 0;
    NovaLangResult none{};
    NovaLangResult one{};
    NovaLangResult transfer{};
    uint64_t emptyTicks = 0;
    uint64_t singleTicks = 0;
    uint64_t batchTicks = 0;
    if (!Measure(scope, empty, none, emptyTicks, calls) || !Measure(scope, single, one, singleTicks, calls) ||
        memcmp(choice, selected, sizeof(selected)) || !Measure(scope, batch, transfer, batchTicks, calls) ||
        memcmp(slots, output, sizeof(output))) {
        return NOVA_LANG_FAILED;
    }
    NovaLangHaloResult result{};
    NovaLangHaloDefinition actual{};
    status = api->haloSetOpacity(scope, &state.halo, 1.0f, &result);
    ++calls;
    if (status != NOVA_LANG_OK) {
        return status;
    }
    status = api->haloCommit(scope, &state.halo, &result);
    ++calls;
    if (status != NOVA_LANG_OK) {
        return status;
    }
    status = api->haloRead(scope, &state.halo, &actual, &result);
    ++calls;
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (actual.opacity != 1.0f || actual.hasLocalId != 1) {
        return NOVA_LANG_FAILED;
    }
    status = api->beginRequest(scope, &state.request);
    ++calls;
    if (status != NOVA_LANG_OK) {
        return status;
    }
    state.postedFrame = scope->frameId;
    status = api->postCompletion(&state.request, state.postedFrame);
    ++calls;
    if (status != NOVA_LANG_OK) {
        return status;
    }

    uint32_t command[NOVA_OUTFIT_COMMAND]{NOVA_OUTFIT_VERSION};
    command[1] = output[selected[0] * 2];
    command[2] = static_cast<uint32_t>(actual.opacity * 255.0f + 0.5f);
    WritePair(command + 3, actual.textureGuid);
    WritePair(command + 5, actual.localId);
    command[7] = none.writtenCount + one.writtenCount + transfer.writtenCount;
    command[8] = none.requiredBytes + one.requiredBytes + transfer.requiredBytes;
    WritePair(command + 9, batchTicks);
    WritePair(command + 11, Frequency());
    command[19] = calls;
    WritePair(command + 20, emptyTicks);
    WritePair(command + 22, singleTicks);
    return NovaGameDraw(scope, command, NOVA_OUTFIT_COMMAND);
}

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest* request, uint64_t value) noexcept {
    if (!Owns(request) || state.delivered || value != state.postedFrame) {
        return NOVA_LANG_STALE;
    }
    state.delivered = true;
    return NOVA_LANG_OK;
}

void NOVA_LANG_CALL Settle(const NovaLangRequest* request, uint32_t status) noexcept {
    if (Owns(request)) {
        if (status != (state.delivered ? NOVA_LANG_OK : NOVA_LANG_CANCELLED)) {
            state.invalid = true;
        }
        state.request = {};
        state.delivered = false;
    }
}

uint32_t NOVA_LANG_CALL StopGame(const NovaLangScope* scope) noexcept {
    if (!Owns(scope) || scope->frameId) {
        return NOVA_LANG_STALE;
    }
    NovaLangHaloResult result{};
    const uint32_t status = api->haloDestroy(scope, &state.halo, &result);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    const bool ok = !state.invalid && !state.request.serial;
    state = {};
    return ok ? NOVA_LANG_OK : NOVA_LANG_FAILED;
}

} // namespace

bool BindNative(NovaLangGame& game) noexcept {
    if (state.owner.registration) {
        return false;
    }
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t badWord = 0;
    if (NovaLangLayout(words, NOVA_LANG_WORD_COUNT) != NOVA_LANG_WORD_COUNT ||
        NovaLangBind(words, NOVA_LANG_WORD_COUNT, &api, &badWord) != NOVA_LANG_OK) {
        return false;
    }
    game = {NOVA_LANG_VERSION, sizeof(game), api, Start, Frame, StopGame, Deliver, Settle};
    return true;
}

} // namespace nova::project
