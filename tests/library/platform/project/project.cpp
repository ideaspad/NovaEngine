#include "project.hpp"
#include "project.h"

#include <string.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

namespace nova::project {

bool Clock(uint64_t& ticks) noexcept {
#if defined(_WIN32)
    LARGE_INTEGER count{};
    if (!QueryPerformanceCounter(&count) || count.QuadPart < 0) {
        return false;
    }
    ticks = static_cast<uint64_t>(count.QuadPart);
#else
    timespec stamp{};
    if (clock_gettime(CLOCK_MONOTONIC, &stamp) != 0) {
        return false;
    }
    ticks = static_cast<uint64_t>(stamp.tv_sec) * 1000000000ull + static_cast<uint64_t>(stamp.tv_nsec);
#endif
    return true;
}

uint64_t Frequency() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER resolution{};
    if (!QueryPerformanceFrequency(&resolution) || resolution.QuadPart <= 0) {
        return 0;
    }
    return static_cast<uint64_t>(resolution.QuadPart);
#else
    return 1000000000ull;
#endif
}

namespace {

// Only one active project on this application thread. The scoped mailbox
// borrows the real frame input until the game's synchronous call returns.
struct Mailbox {
    NovaLangScope scope{};
    const FrameInput* input = nullptr;
    FrameOutput output{};
    bool read = false;
    bool written = false;
};

thread_local Game* active = nullptr;
thread_local Mailbox* frame = nullptr;
static_assert(kInputCapacity == NOVA_OUTFIT_EDGES);

bool Live(void* context, uint32_t slot, uint32_t generation) noexcept {
    // The project's two outfit slots share the lifetime of this game instance.
    return active && context == active && frame && slot < 2 && generation == active->session.generation;
}

bool Owns(const NovaLangRequest* request) noexcept {
    return active && request && request->id == active->session.id &&
           request->generation == active->session.generation && request->registration == active->session.registration &&
           request->serial;
}

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest* request, uint64_t value) noexcept {
    if (!Owns(request) || !value || frame) {
        return NOVA_LANG_STALE;
    }
    uint64_t before = 0;
    uint64_t after = 0;
    const bool started = Clock(before);
    const uint32_t status = active->table.deliver(request, value);
    if (Clock(after) && started && after >= before) {
        active->callbackTicks += after - before;
    } else {
        active->callbackFrequency = 0;
    }
    if (status == NOVA_LANG_OK) {
        active->delivered = *request;
        ++active->callbacks;
    }
    return status;
}

void NOVA_LANG_CALL Settle(const NovaLangRequest* request, uint32_t status) noexcept {
    if (Owns(request)) {
        uint64_t before = 0;
        uint64_t after = 0;
        const bool started = status == NOVA_LANG_OK && Clock(before);
        active->table.settle(request, status);
        if (status == NOVA_LANG_OK) {
            if (Clock(after) && started && after >= before) {
                active->callbackTicks += after - before;
            } else {
                active->callbackFrequency = 0;
            }
        }
        ++active->settled;
        if (status == NOVA_LANG_CANCELLED) {
            ++active->cancelled;
        }
    }
}

uint64_t Pair(const uint32_t* words) noexcept {
    return (uint64_t{words[1]} << 32) | words[0];
}

uint32_t Check(const NovaLangScope* scope, const uint32_t* words, uint32_t count, uint32_t expected) noexcept {
    const uintptr_t target = reinterpret_cast<uintptr_t>(words);
    const uintptr_t owner = reinterpret_cast<uintptr_t>(scope);
    const uintptr_t size = expected * sizeof(uint32_t);
    if (!target || !owner || target % alignof(uint32_t) || owner % alignof(NovaLangScope) || count != expected ||
        target > UINTPTR_MAX - size || owner > UINTPTR_MAX - sizeof(*scope) ||
        (target <= owner ? owner - target < size : target - owner < sizeof(*scope))) {
        return NOVA_LANG_INVALID;
    }
    if (!active || !frame || scope->id != frame->scope.id || scope->generation != frame->scope.generation ||
        scope->registration != frame->scope.registration || scope->frameId != frame->scope.frameId) {
        return NOVA_LANG_STALE;
    }
    return words[0] == NOVA_OUTFIT_VERSION ? NOVA_LANG_OK : NOVA_LANG_INCOMPATIBLE;
}

} // namespace

resources::Key Texture() noexcept {
    return {0xc300000000000012ull, 7, 1, resources::Kind::Texture};
}

bool Supports(void*, uint64_t guid, const resources::FieldSpec* fields, uint32_t count) noexcept {
    if (guid != 0xa001002003004005ull || !fields || !count || count > 2 || fields[0].id != 1 ||
        fields[0].kind != resources::Kind::Texture) {
        return false;
    }
    if (count == 1) {
        return true;
    }
    float value = 0;
    static_assert(sizeof(value) == sizeof(fields[1].bits));
    memcpy(&value, &fields[1].bits, sizeof(value));
    return fields[1].id == 2 && fields[1].kind == resources::Kind::Float32 && value >= 0.0f && value <= 1.0f;
}

Status Attach(Game& game, RuntimeToken runtime, const NovaLangGame& table) noexcept {
    if (active || game.session.registration) {
        return Status::Conflict;
    }
    if (table.version != NOVA_LANG_VERSION || table.bytes != sizeof(table) || !table.api || !table.start ||
        !table.frame || !table.stop || !table.deliver || !table.settle) {
        return Status::Incompatible;
    }
    NovaLangScope session{};
    const uint32_t bound = language::Attach(runtime, table.api, {&game, Live, Deliver, Settle}, session);
    if (bound != NOVA_LANG_OK) {
        return language::ToRuntime(bound);
    }
    const NovaLangGame copy = table;
    game = {};
    game.table = copy;
    game.session = session;
    game.callbackFrequency = Frequency();
    active = &game;
    const uint32_t status = game.table.start(&game.session);
    if (status != NOVA_LANG_OK) {
        // Start publishes the game instance only after HaloCreate succeeds.
        if (language::Quiesce(game.session) != NOVA_LANG_OK || language::Detach(game.session) != NOVA_LANG_OK) {
            return Status::Failed;
        }
        active = nullptr;
    }
    return language::ToRuntime(status);
}

Status Play(Game& game, const FrameView& view, const FrameInput& input, FrameOutput& output) noexcept {
    if (active != &game || frame || game.frames != game.callbacks || game.callbacks != game.settled) {
        return Status::Conflict;
    }
    if (input.outfit > 1 || input.count > kInputCapacity || (input.count && !input.edges)) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < input.count; ++i) {
        const InputEdge& edge = input.edges[i];
        if (edge.generation != input.state.generation || edge.code >= 64 || edge.kind > InputKind::Uncapture) {
            return Status::Invalid;
        }
    }
    Mailbox box{};
    const uint32_t entered = language::EnterFrame(game.session, view, box.scope);
    if (entered != NOVA_LANG_OK) {
        return language::ToRuntime(entered);
    }
    box.input = &input;
    frame = &box;
    const uint32_t played = game.table.frame(&box.scope, view.monotonicNs, view.elapsedNs);
    frame = nullptr;
    const uint32_t left = language::LeaveFrame(box.scope);
    if (played != NOVA_LANG_OK || left != NOVA_LANG_OK) {
        return language::ToRuntime(played != NOVA_LANG_OK ? played : left);
    }
    if (!box.written) {
        return Status::Failed;
    }
    ++game.frames;
    output = box.output;
    return Status::Ok;
}

Status Stop(Game& game) noexcept {
    if (!game.session.registration) {
        return Status::Ok;
    }
    if (active != &game || frame) {
        return Status::Conflict;
    }
    const uint32_t quiet = language::Quiesce(game.session);
    if (quiet != NOVA_LANG_OK) {
        return language::ToRuntime(quiet);
    }
    const uint32_t stopped = game.table.stop(&game.session);
    const uint32_t detached = language::Detach(game.session);
    if (detached != NOVA_LANG_OK) {
        return language::ToRuntime(detached);
    }
    active = nullptr;
    game.table = {};
    return language::ToRuntime(stopped);
}

} // namespace nova::project

extern "C" uint32_t NOVA_LANG_CALL NovaGameInput(const NovaLangScope* scope, uint32_t* words, uint32_t count) {
    using namespace nova::project;
    const uint32_t status = Check(scope, words, count, NOVA_OUTFIT_INPUT);
    if (status != NOVA_LANG_OK || frame->read) {
        return status != NOVA_LANG_OK ? status : NOVA_LANG_CONFLICT;
    }
    const FrameInput& input = *frame->input;
    words[1] = input.outfit;
    words[2] = static_cast<uint32_t>(input.state.pressed & 1);
    words[3] = static_cast<uint32_t>((input.state.captured >> 1) & 1);
    words[4] = input.count;
    for (uint32_t i = 0; i < input.count; ++i) {
        const nova::InputEdge& edge = input.edges[i];
        words[5 + i] = static_cast<uint32_t>(edge.kind) | (edge.code << 8);
    }
    frame->read = true;
    return NOVA_LANG_OK;
}

extern "C" uint32_t NOVA_LANG_CALL NovaGameDraw(const NovaLangScope* scope, const uint32_t* words, uint32_t count) {
    using namespace nova::project;
    const uint32_t status = Check(scope, words, count, NOVA_OUTFIT_COMMAND);
    if (status != NOVA_LANG_OK || !frame->read || frame->written) {
        return status != NOVA_LANG_OK ? status : NOVA_LANG_CONFLICT;
    }
    const FrameOutput draw{words[1], words[2], Pair(words + 3), Pair(words + 5)};
    const uint64_t frequency = Pair(words + 11);
    if (draw.outfit > 1 || draw.alpha > 255 || draw.guid != Texture().guid || draw.localId != Texture().localId ||
        words[7] != 3 || words[8] != 24 || !frequency || (active->frames && active->batchFrequency != frequency) ||
        words[13] != NOVA_LIBRARY_MANAGED) {
        return NOVA_LANG_INVALID;
    }
    active->managed = words[13] != 0;
    active->batched += words[7];
    active->copiedBytes += words[8];
    active->batchTicks += Pair(words + 9);
    active->emptyTicks += Pair(words + 20);
    active->singleTicks += Pair(words + 22);
    active->batchFrequency = frequency;
    active->managedBytes += Pair(words + 14);
    for (uint32_t i = 0; i < 3; ++i) {
        active->gc[i] = words[16 + i];
    }
    active->sdkCalls += words[19];
    frame->output = draw;
    frame->written = true;
    return NOVA_LANG_OK;
}
