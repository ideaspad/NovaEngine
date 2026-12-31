// Exercise the actual no-Halo binding. Callbacks supply raw V2 words independently of the C# writer.
#include "project.hpp"
#include "project.h"
#include <stdio.h>
#include <stdlib.h>

extern "C" uint32_t NOVA_LANG_CALL NovaGameInput(const NovaLangScope*, uint32_t*, uint32_t);
extern "C" uint32_t NOVA_LANG_CALL NovaGameDraw(const NovaLangScope*, const uint32_t*, uint32_t);

namespace {
using namespace nova;
using namespace nova::project;

constexpr uint32_t kVersion = 0x4e470002;
constexpr uint32_t kInputWords = 9 + 4 * 64;
constexpr uint32_t kOutputWords = 3 + 10 * 128;
static_assert(kMaxSprites == 128);
#ifdef NOVA_GAME_TEXTURES
constexpr resources::Key kExpected[] = NOVA_GAME_TEXTURES;
#elif defined(NOVA_GAME_SLICE)
constexpr resources::Key kExpected[] = {{NOVA_GAME_TEXTURE, NOVA_GAME_SLICE, 1, resources::Kind::Texture}};
#else
constexpr resources::Key kExpected[] = {{NOVA_GAME_TEXTURE, 0, 0, resources::Kind::Texture}};
#endif
constexpr uint32_t kSlots = sizeof(kExpected) / sizeof(kExpected[0]);
Game game{};
NovaLangScope last{};
uint32_t stops = 0;
uint32_t settlements = 0;
bool stopping = false;

void Check(bool ok, const char* expression, int line) {
    if (!ok) {
        fprintf(stderr, "game protocol failed at line %d: %s\n", line, expression);
        exit(1);
    }
}
#define CHECK(expr) Check((expr), #expr, __LINE__)

uint32_t NOVA_LANG_CALL Begin(const NovaLangScope* scope) {
    CHECK(Stop(game) == Status::Conflict);
    CHECK(game.session.registration && scope != &game.session);
    CHECK(game.textureCount == kSlots);
    for (uint32_t i = 0; i < kSlots; ++i) {
        CHECK(game.textures[i] == kExpected[i]);
    }
    return NOVA_LANG_OK;
}

uint32_t NOVA_LANG_CALL Draw(const NovaLangScope* scope, uint64_t, uint64_t) {
    uint32_t input[kInputWords]{kVersion - 1};
    uint32_t words[kOutputWords]{kVersion, 1, 128};
    CHECK(NovaGameDraw(scope, words, kOutputWords) == NOVA_LANG_CONFLICT);
    CHECK(NovaGameInput(scope, input, kInputWords) == NOVA_LANG_INCOMPATIBLE);
    input[0] = kVersion;
    CHECK(NovaGameInput(&last, input, kInputWords) == NOVA_LANG_STALE);
    // The C# callback receives a writable scope pointer. Changing that copy
    // cannot change the authoritative registration used by Check or LeaveFrame.
    NovaLangScope& borrowed = *const_cast<NovaLangScope*>(scope);
    const uint64_t registration = scope->registration;
    borrowed.registration = 0;
    CHECK(NovaGameInput(scope, input, kInputWords) == NOVA_LANG_STALE);
    borrowed.registration = registration;
    CHECK(NovaGameInput(scope, input, kInputWords) == NOVA_LANG_OK);
    CHECK(input[1] == 100 && input[2] == 200 && input[4] == 1 && input[10] == 63);
    CHECK(NovaGameInput(scope, input, kInputWords) == NOVA_LANG_CONFLICT);
    last = *scope;
    for (uint32_t i = 0; i < 128; ++i) {
        uint32_t* row = words + 3 + i * 10;
        row[0] = row[4] = 0x3f800000u;
        row[6] = 0xffff0000u;
        row[7] = i + 1;
        row[8] = kSlots - 1 - i % kSlots;
        row[9] = i < 2 ? 0 : UINT32_MAX - i;
    }
    uint32_t* tail = words + kOutputWords - 10;
    words[0] = kVersion - 1;
    CHECK(NovaGameDraw(scope, words, kOutputWords) == NOVA_LANG_INCOMPATIBLE);
    words[0] = kVersion;
    CHECK(NovaGameDraw(scope, words, kOutputWords - 1) == NOVA_LANG_INVALID);
    tail[8] = kSlots;
    CHECK(NovaGameDraw(scope, words, kOutputWords) == NOVA_LANG_INVALID);
    tail[8] = 0;
    tail[9] = UINT32_MAX - 2;
    CHECK(NovaGameDraw(scope, words, kOutputWords) == NOVA_LANG_INVALID);
    tail[9] = UINT32_MAX;
    tail[5] = 0x7fc00000u;
    CHECK(NovaGameDraw(scope, words, kOutputWords) == NOVA_LANG_INVALID);
    tail[5] = 0;
    // First retry short to detect a partially copied prefix, then exercise full capacity.
    words[2] = game.frames ? 128u : 1u;
    const uint32_t length = 3 + words[2] * 10;
    CHECK(NovaGameDraw(scope, words, length) == NOVA_LANG_OK);
    CHECK(NovaGameDraw(scope, words, length) == NOVA_LANG_CONFLICT);
    return NOVA_LANG_OK;
}

uint32_t NOVA_LANG_CALL End(const NovaLangScope* scope) {
    ++stops;
    if (!stopping) {
        stopping = true;
        CHECK(Stop(game) == Status::Conflict);
        stopping = false;
    }
    CHECK(scope != &game.session && game.session.registration == scope->registration);
    return NOVA_LANG_OK;
}
uint32_t NOVA_LANG_CALL UnexpectedPending(const NovaLangScope*) { return NOVA_LANG_PENDING; }
uint32_t NOVA_LANG_CALL ExitFrame(const NovaLangScope* scope, uint64_t, uint64_t) {
    uint32_t input[kInputWords]{kVersion};
    CHECK(NovaGameInput(scope, input, kInputWords) == NOVA_LANG_OK);
    CHECK(Stop(game) == Status::Conflict);
    return game.table.api->requestStop(scope);
}
uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest*, uint64_t) { return NOVA_LANG_OK; }
void NOVA_LANG_CALL Settle(const NovaLangRequest* request, uint32_t status) {
    CHECK(status == NOVA_LANG_CANCELLED && request->registration == game.session.registration);
    if (++settlements == 1) {
        // First cancellation runs synchronously inside Stop. The second is
        // performed by the runtime pump after a game-requested exit.
        CHECK(Stop(game) == Status::Conflict);
    }
}

Status Step(void*, const FrameView& view) noexcept {
    const InputEdge edge{1, InputKind::Press, 63};
    FrameOutput output{};
    const FrameInput input{&edge, 1, {}, 0, 100, 200};
    const uint64_t before = game.frames;
    game.textureCount = 0;
    CHECK(Play(game, view, input, output) == Status::Incompatible);
    game.textureCount = kSlots;
    game.textures[kSlots - 1].guid = 0;
    CHECK(Play(game, view, input, output) == Status::Incompatible);
    game.textures[kSlots - 1] = kExpected[kSlots - 1];
    CHECK(Play(game, {view.token, 1, 2}, input, output) == Status::Invalid);
    CHECK(Play(game, view, {nullptr, 0, {0}, 0, 100, 200}, output) == Status::Invalid);
    CHECK(game.frames == before && !output.count);
    CHECK(Play(game, view, {&edge, 1, {}, 0, 100, 200}, output) == Status::Ok);
    CHECK(output.guid == kExpected[0].guid && output.localId == kExpected[0].localId);
    CHECK(output.outfit == 1 && output.sprites[0].texture == kSlots - 1);
    CHECK(output.sprites[0].rgba == 0xffff0000u && output.sprites[0].m00 == 1.0f);
    if (game.frames == 1) {
        CHECK(output.count == 1 && output.sprites[1].tag == 0);
    } else {
        CHECK(output.count == 128 && output.sprites[127].objectId == UINT32_MAX);
        CHECK(output.sprites[127].tag == 128 && output.sprites[127].texture == 0);
    }
    return Status::Ok;
}

Status ExitStep(void*, const FrameView& view) noexcept {
    FrameOutput output{};
    CHECK(Play(game, view, {nullptr, 0, {}, 0, 100, 200}, output) == Status::Ok);
    CHECK(!output.count && output.guid == kExpected[0].guid);
    return Status::Ok;
}
} // namespace

int main() {
    uint32_t layout[NOVA_LANG_WORD_COUNT]{};
    uint32_t bad = 0;
    const NovaLangApi* api = nullptr;
    CHECK(NovaLangLayout(layout, NOVA_LANG_WORD_COUNT) == NOVA_LANG_WORD_COUNT);
    CHECK(NovaLangBind(layout, NOVA_LANG_WORD_COUNT, &api, &bad) == NOVA_LANG_OK);
    const NovaLangGame table{NOVA_LANG_VERSION, sizeof(NovaLangGame), api, Begin, Draw, End, Deliver, Settle};
    const RuntimeConfig config{};
    RuntimeToken runtime{};
    CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
    CHECK(Start(runtime) == Status::Ok && Texture() == kExpected[0]);
    CHECK(Attach(game, runtime, table) == Status::Ok);
    FrameReport report{};
    for (uint64_t tick = 1; tick <= 2; ++tick) {
        CHECK(RunHeadlessFrame(runtime, {tick}, {nullptr, Step}, report) == Status::Ok && report.closed);
    }
    NovaLangRequest first{};
    CHECK(api->beginRequest(&game.session, &first) == NOVA_LANG_OK);
    CHECK(game.frames == 2 && Stop(game) == Status::Ok && settlements == 1);
    CHECK(Stop(game) == Status::Ok && stops == 1 && !game.session.registration);
    NovaLangGame broken = table;
    broken.start = UnexpectedPending;
    CHECK(Attach(game, runtime, broken) == Status::Invalid && !game.session.registration && stops == 1);
    broken = table;
    broken.stop = UnexpectedPending;
    CHECK(Attach(game, runtime, broken) == Status::Ok);
    CHECK(Stop(game) == Status::Invalid && !game.session.registration);
    NovaLangGame closing = table;
    closing.frame = ExitFrame;
    CHECK(Attach(game, runtime, closing) == Status::Ok && game.session.registration != last.registration);
    CHECK(api->postCompletion(&first, 123) == NOVA_LANG_STALE);
    NovaLangRequest second{};
    CHECK(api->beginRequest(&game.session, &second) == NOVA_LANG_OK);
    CHECK(RunHeadlessFrame(runtime, {3}, {nullptr, ExitStep}, report) == Status::Cancelled);
    CHECK(report.closed && report.entered && !report.submitted && report.firstError == Status::Cancelled);
    CHECK(Stop(game) == Status::Pending && game.session.registration == second.registration && stops == 1);
    CHECK(Pump(runtime) == Status::Ok && settlements == 2);
    CHECK(Stop(game) == Status::Ok && stops == 2 && !game.session.registration);
    CHECK(RequestStop(runtime) == Status::Ok && Pump(runtime) == Status::Ok && Release(runtime) == Status::Ok);
    printf("Nova.Game protocol v2: %u texture slots, two draw frames and one stop frame passed\n", kSlots);
}
