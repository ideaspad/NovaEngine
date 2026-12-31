// Managed game template. Copy as project.cpp and declare texture keys in project.h.
#include "project.hpp"
#include "project.h"
#include <string.h>

#if defined(_WIN32)
#define NOVA_GAME_EXPORT __declspec(dllexport)
#else
#define NOVA_GAME_EXPORT __attribute__((visibility("default")))
#endif

namespace nova::project {
namespace {
constexpr uint32_t kProtocol = 0x4e470002;
constexpr uint32_t kHeader = 9;
constexpr uint32_t kEdge = 4;
constexpr uint32_t kSprite = 10;
static_assert(kInputCapacity == 64 && kMaxSprites == 128 && sizeof(float) == sizeof(uint32_t));

// Slot order is shared with GameFrame.Draw. An explicit slice zero is distinct
// from the entire image. Only the game header defines these project keys.
#if defined(NOVA_GAME_TEXTURES)
constexpr resources::Key kTextures[] = NOVA_GAME_TEXTURES;
#elif defined(NOVA_GAME_SLICE)
constexpr resources::Key kTextures[] = {{NOVA_GAME_TEXTURE, NOVA_GAME_SLICE, 1, resources::Kind::Texture}};
#else
constexpr resources::Key kTextures[] = {{NOVA_GAME_TEXTURE, 0, 0, resources::Kind::Texture}};
#endif
constexpr uint32_t kTextureCount = sizeof(kTextures) / sizeof(kTextures[0]);
static_assert(kTextureCount && sizeof(kTextures) <= sizeof(Game::textures), "Invalid texture slot count");

constexpr bool ValidTextures() noexcept {
    for (uint32_t i = 0; i < kTextureCount; ++i) {
        const resources::Key& key = kTextures[i];
        if (!key.guid || key.type != resources::Kind::Texture || key.variant || key.hasLocalId > 1 ||
            (!key.hasLocalId && key.localId)) {
            return false;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (key == kTextures[j]) {
                return false;
            }
        }
    }
    return true;
}
static_assert(ValidTextures(), "Invalid or duplicate texture key in project.h");

struct Exchange {
    NovaLangScope scope{};
    const FrameInput* input = nullptr;
    FrameOutput output{};
    bool read = false;
    bool written = false;
};
thread_local Exchange* frame = nullptr;
// Lifecycle callbacks run outside the frame exchange. In particular Stop can
// synchronously settle requests while Quiesce still owns the registration.
thread_local bool inLifecycle = false;

struct LifecycleGuard {
    LifecycleGuard() noexcept { inLifecycle = true; }
    ~LifecycleGuard() { inLifecycle = false; }
};

Status CallbackResult(uint32_t code) noexcept {
    // Unlike Quiesce, the game callbacks are synchronous and never polled.
    return code == NOVA_LANG_PENDING ? Status::Invalid : language::ToRuntime(code);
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
    if (!frame || scope->id != frame->scope.id || scope->generation != frame->scope.generation ||
        scope->registration != frame->scope.registration || scope->frameId != frame->scope.frameId) {
        return NOVA_LANG_STALE;
    }
    return words[0] == kProtocol ? NOVA_LANG_OK : NOVA_LANG_INCOMPATIBLE;
}

} // namespace

resources::Key Texture() noexcept {
    return kTextures[0];
}

bool Supports(void*, uint64_t, const resources::FieldSpec*, uint32_t) noexcept {
    return false; // Default project uses only built-in resources.
}

Status Attach(Game& game, RuntimeToken runtime, const NovaLangGame& table) noexcept {
    if (frame || inLifecycle || game.session.registration) {
        return Status::Conflict;
    }
    if (table.version != NOVA_LANG_VERSION || table.bytes != sizeof(table) || !table.api || !table.start ||
        !table.frame || !table.stop || !table.deliver || !table.settle) {
        return Status::Incompatible;
    }
    NovaLangScope session{};
    const uint32_t bound = language::Attach(runtime, table.api, {nullptr, nullptr, table.deliver, table.settle}, session);
    if (bound != NOVA_LANG_OK) {
        return language::ToRuntime(bound);
    }
    const NovaLangGame copy = table;
    game = {};
    game.table = copy;
    game.session = session;
    game.managed = true;
    game.textureCount = kTextureCount;
    for (uint32_t i = 0; i < kTextureCount; ++i) {
        game.textures[i] = kTextures[i];
    }
    // Managed callbacks receive a pointer to a disposable copy. Keep the
    // authoritative session and frame scopes private for validation and cleanup.
    uint32_t status = NOVA_LANG_FAILED;
    {
        const LifecycleGuard guard;
        status = game.table.start(&session);
    }
    if (status != NOVA_LANG_OK) {
        game.table.stop = nullptr;
        if (Stop(game) != Status::Ok) {
            return Status::Failed;
        }
    }
    return CallbackResult(status);
}

Status Play(Game& game, const FrameView& view, const FrameInput& input, FrameOutput& output) noexcept {
    if (frame || inLifecycle || !game.table.frame || !game.table.stop) {
        return Status::Conflict;
    }
    if (game.textureCount != kTextureCount) {
        return Status::Incompatible;
    }
    for (uint32_t i = 0; i < kTextureCount; ++i) {
        if (game.textures[i] != kTextures[i]) {
            return Status::Incompatible;
        }
    }
    if (view.elapsedNs > view.monotonicNs || !input.width || !input.height || !input.state.generation ||
        input.outfit > 1 || input.count > kInputCapacity || (input.count && !input.edges)) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < input.count; ++i) {
        const InputEdge& edge = input.edges[i];
        if (edge.generation != input.state.generation || edge.code >= 64 || edge.kind > InputKind::Uncapture) {
            return Status::Invalid;
        }
    }
    Exchange box{};
    const uint32_t entered = language::EnterFrame(game.session, view, box.scope);
    if (entered != NOVA_LANG_OK) {
        return language::ToRuntime(entered);
    }
    box.input = &input;
    frame = &box;
    NovaLangScope scope = box.scope;
    const uint32_t played = game.table.frame(&scope, view.monotonicNs, view.elapsedNs);
    frame = nullptr;
    const uint32_t left = language::LeaveFrame(box.scope);
    if (played != NOVA_LANG_OK || left != NOVA_LANG_OK) {
        return played != NOVA_LANG_OK ? CallbackResult(played) : language::ToRuntime(left);
    }
    if (!box.written) {
        RuntimeInfo info{};
        if (QueryRuntime(view.token.runtime, info) != Status::Ok || !info.stopRequested) {
            return Status::Failed;
        }
        box.output.guid = Texture().guid;
        box.output.localId = Texture().localId;
        box.output.outfit = input.outfit;
    }
    ++game.frames;
    output = box.output;
    return Status::Ok;
}

Status Stop(Game& game) noexcept {
    if (!game.session.registration) {
        return Status::Ok;
    }
    if (frame || inLifecycle) {
        return Status::Conflict;
    }
    const LifecycleGuard guard;
    const uint32_t quiet = language::Quiesce(game.session);
    if (quiet != NOVA_LANG_OK) {
        return language::ToRuntime(quiet);
    }
    NovaLangScope scope = game.session;
    const uint32_t stopped = game.table.stop ? game.table.stop(&scope) : NOVA_LANG_OK;
    game.table.stop = nullptr;
    const uint32_t detached = language::Detach(game.session);
    if (detached != NOVA_LANG_OK) {
        return language::ToRuntime(detached);
    }
    game.table = {};
    return CallbackResult(stopped);
}

} // namespace nova::project

extern "C" NOVA_GAME_EXPORT uint32_t NOVA_LANG_CALL NovaGameInput(const NovaLangScope* scope, uint32_t* words,
                                                                uint32_t count) {
    using namespace nova::project;
    const uint32_t result = Check(scope, words, count, kHeader + nova::kInputCapacity * kEdge);
    if (result != NOVA_LANG_OK) {
        return result;
    }
    if (frame->read) {
        return NOVA_LANG_CONFLICT;
    }
    const FrameInput& input = *frame->input;
    words[1] = input.width;
    words[2] = input.height;
    words[3] = input.outfit;
    words[4] = input.count;
    words[5] = static_cast<uint32_t>(input.state.pressed);
    words[6] = static_cast<uint32_t>(input.state.pressed >> 32);
    words[7] = static_cast<uint32_t>(input.state.captured);
    words[8] = static_cast<uint32_t>(input.state.captured >> 32);
    for (uint32_t i = 0; i < input.count; ++i) {
        const auto& edge = input.edges[i];
        uint32_t* row = words + kHeader + i * kEdge;
        row[0] = static_cast<uint32_t>(edge.kind) | (edge.hasPosition ? 256u : 0u) | (edge.injected ? 512u : 0u);
        row[1] = edge.code;
        row[2] = static_cast<uint32_t>(edge.x);
        row[3] = static_cast<uint32_t>(edge.y);
    }
    frame->read = true;
    return NOVA_LANG_OK;
}

extern "C" NOVA_GAME_EXPORT uint32_t NOVA_LANG_CALL NovaGameDraw(const NovaLangScope* scope, const uint32_t* words,
                                                               uint32_t count) {
    using namespace nova::project;
    if (count < 3 || count > 3 + kMaxSprites * kSprite) {
        return NOVA_LANG_INVALID;
    }
    const uint32_t result = Check(scope, words, count, count);
    if (result != NOVA_LANG_OK) {
        return result;
    }
    if (!frame->read || frame->written) {
        return NOVA_LANG_CONFLICT;
    }
    if (words[1] > 1 || !words[2] || words[2] > kMaxSprites || count != 3 + words[2] * kSprite) {
        return NOVA_LANG_INVALID;
    }
    // A rejected tail must leave the exchange untouched for a shorter retry.
    for (uint32_t i = 0; i < words[2]; ++i) {
        const uint32_t* row = words + 3 + i * kSprite;
        if (row[8] >= kTextureCount) {
            return NOVA_LANG_INVALID;
        }
        // Reject NaN and infinity from the original IEEE 754 words, even in fast-math builds.
        for (uint32_t j = 0; j < 6; ++j) {
            if ((row[j] & 0x7f800000u) == 0x7f800000u) {
                return NOVA_LANG_INVALID;
            }
        }
        if (row[9]) {
            for (uint32_t j = 0; j < i; ++j) {
                if (words[3 + j * kSprite + 9] == row[9]) {
                    return NOVA_LANG_INVALID;
                }
            }
        }
    }
    FrameOutput& staged = frame->output;
    for (uint32_t i = 0; i < words[2]; ++i) {
        const uint32_t* row = words + 3 + i * kSprite;
        float m[6]{};
        memcpy(m, row, sizeof(m));
        staged.sprites[i] = {m[0], m[1], m[2], m[3], m[4], m[5], row[6], row[7], row[8], row[9]};
    }
    staged.guid = Texture().guid;
    staged.localId = Texture().localId;
    staged.outfit = words[1];
    staged.count = words[2];
    frame->written = true;
    return NOVA_LANG_OK;
}
