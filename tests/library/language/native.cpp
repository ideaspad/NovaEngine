// External Windows host. Only the three relocated SDKs and fixture values are available.
#include <nova/language_host.hpp>

#include "vectors.h"
#include "utf8_vectors.hpp"

#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

extern "C" int NovaLanguageCheckC99(const NovaLangApi* expected, const NovaLangScope* scope);

namespace {
using namespace nova;
using namespace nova::language;

#define NOVA_CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "language consumer failed at line %d: %s\n", __LINE__, #condition); \
        return false; \
    } \
} while (false)

constexpr uint32_t kVectorCount = sizeof(kV04Vectors) / sizeof(kV04Vectors[0]);
constexpr uint64_t kPayload = UINT64_C(0xfedcba9876543210);
static_assert(kVectorCount == 22);
static_assert(sizeof(NovaLangScope) == 24 && alignof(NovaLangScope) == 8);
static_assert(sizeof(NovaLangBatch) == 48 && offsetof(NovaLangBatch, output) == 40);
static_assert(sizeof(NovaLangText) == 48 && offsetof(NovaLangText, input) == 32);
static_assert(sizeof(NovaLangHaloDefinition) == 24 && offsetof(NovaLangHaloDefinition, opacity) == 20);
static_assert(sizeof(NovaLangHaloResult) == 16 && offsetof(NovaLangHaloResult, field) == 8);

const NovaLangApi* gApi = nullptr;

bool Bind() {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t bad = 0;
    NOVA_CHECK(NovaLangLayout(words, NOVA_LANG_WORD_COUNT) == NOVA_LANG_WORD_COUNT);
    NOVA_CHECK(words[2] == sizeof(void*) && words[3] == 1 && words[4] == 1 && words[5] == RuntimeVersion());
    NOVA_CHECK(NovaLangBind(words, NOVA_LANG_WORD_COUNT, &gApi, &bad) == NOVA_LANG_OK);
    NOVA_CHECK(bad == UINT32_MAX && gApi && gApi->bytes == sizeof(*gApi) && gApi->version == NOVA_LANG_VERSION);
    struct Mapping {
        Status runtime;
        uint32_t transport;
    };
    constexpr Mapping kCodes[] = {
        {Status::Ok, NOVA_LANG_OK}, {Status::Pending, NOVA_LANG_PENDING},
        {Status::Unsupported, NOVA_LANG_UNSUPPORTED}, {Status::Unavailable, NOVA_LANG_UNAVAILABLE},
        {Status::Invalid, NOVA_LANG_INVALID}, {Status::Stale, NOVA_LANG_STALE},
        {Status::Capacity, NOVA_LANG_CAPACITY}, {Status::Conflict, NOVA_LANG_CONFLICT},
        {Status::Cancelled, NOVA_LANG_CANCELLED}, {Status::Failed, NOVA_LANG_FAILED},
        {Status::Incompatible, NOVA_LANG_INCOMPATIBLE}, {Status::WrongThread, NOVA_LANG_WRONG_THREAD},
        {Status::Reentrant, NOVA_LANG_REENTRANT}
    };
    for (const Mapping& code : kCodes) {
        NOVA_CHECK(FromRuntime(code.runtime) == code.transport && ToRuntime(code.transport) == code.runtime);
    }
    NOVA_CHECK(FromRuntime(static_cast<Status>(UINT32_MAX)) == NOVA_LANG_FAILED);
    NOVA_CHECK(ToRuntime(UINT32_MAX) == Status::Failed);
    return true;
}

bool Batch(const NovaLangScope& scope, const V04Vector& test, V04Result expected) {
    alignas(4) uint8_t arena[24];
    memset(arena, 0xa5, sizeof(arena));
    uint8_t* const output = arena + 4;
    NovaLangBatch call{NOVA_LANG_VERSION, sizeof(NovaLangBatch), scope.id, scope.generation, test.count,
                       test.stride, test.readable, test.capacity, test.input, output};
    switch (test.mutation) {
    case V04_NORMAL: break;
    case V04_NULL_BOTH: call.input = nullptr; call.output = nullptr; break;
    case V04_NULL_INPUT: call.input = nullptr; break;
    case V04_NULL_OUTPUT: call.output = nullptr; break;
    case V04_UNALIGNED_INPUT: call.input = reinterpret_cast<const uint8_t*>(test.input) + 1; break;
    case V04_UNALIGNED_OUTPUT: call.output = output + 1; break;
    case V04_BAD_VERSION: ++call.version; break;
    case V04_SHORT_HEADER: --call.bytes; break;
    case V04_STALE_TOKEN: ++call.generation; break;
    default: return false;
    }
    NovaLangResult result{UINT32_MAX, UINT32_MAX, UINT32_MAX};
    const uint32_t code = gApi->batch(&scope, &call, &result);
    NOVA_CHECK(code == expected.status && result.status == code && result.requiredBytes == expected.requiredBytes);
    NOVA_CHECK(result.writtenCount == expected.writtenCount);
    uint8_t reference[sizeof(arena)];
    memset(reference, 0xa5, sizeof(reference));
    if (expected.writtenCount) {
        NOVA_CHECK(expected.requiredBytes <= sizeof(kV04Output));
        memcpy(reference + 4, kV04Output, expected.requiredBytes);
    }
    NOVA_CHECK(memcmp(reference, arena, sizeof(arena)) == 0);
    return true;
}

bool Probe(const NovaLangScope& scope, uint32_t code = NOVA_LANG_OK) {
    const V04Vector& first = kV04Vectors[0];
    return Batch(scope, first, code ? V04Result{code, 0, 0} : first.expected);
}

bool Text(const NovaLangScope& scope, const Utf8Vector& test) {
    uint8_t output[34];
    memset(output, 0xa5, sizeof(output));
    NovaLangText request{NOVA_LANG_VERSION, sizeof(NovaLangText), scope.id, scope.generation,
                         test.length, test.readable, test.capacity, 0, test.readable ? test.input : nullptr,
                         test.capacity ? output + 1 : nullptr};
    NovaLangTextResult result{UINT32_MAX, UINT32_MAX, UINT32_MAX};
    const uint32_t code = gApi->copyUtf8(&scope, &request, &result);
    NOVA_CHECK(code == test.status && result.status == code && result.requiredBytes == test.required);
    NOVA_CHECK(result.writtenBytes == test.written);
    uint8_t reference[sizeof(output)];
    memset(reference, 0xa5, sizeof(reference));
    memcpy(reference + 1, test.input, test.written);
    NOVA_CHECK(memcmp(reference, output, sizeof(output)) == 0);
    return true;
}

bool CheckTransport(const NovaLangScope& scope) {
    const int c99 = NovaLanguageCheckC99(gApi, &scope);
    printf("C consumer result=%d words=%u\n", c99, NOVA_LANG_WORD_COUNT);
    NOVA_CHECK(c99 == 0);
    for (const V04Vector& test : kV04Vectors) {
        printf("batch %s expected=%u\n", test.name, test.expected.status);
        NOVA_CHECK(Batch(scope, test, test.expected));
        if (test.expected.status != V04_OK) {
            NOVA_CHECK(Probe(scope));
        }
    }
    for (const Utf8Vector& test : kUtf8Vectors) {
        printf("text %s expected=%u\n", test.name, test.status);
        NOVA_CHECK(Text(scope, test));
        if (test.status != NOVA_LANG_OK) {
            NOVA_CHECK(Text(scope, kUtf8Vectors[kRetry]));
        }
    }
    // Overlap with another record or the descriptor must fail before the first write.
    uint32_t data[]{7, 2, 9, 4, 0xa5a5a5a5u};
    NovaLangBatch batch{NOVA_LANG_VERSION, sizeof(NovaLangBatch), scope.id, scope.generation,
                        2, 8, 16, 16, data, data + 1};
    NovaLangResult result{};
    NOVA_CHECK(gApi->batch(&scope, &batch, &result) == NOVA_LANG_INVALID);
    NOVA_CHECK(result.status == NOVA_LANG_INVALID && !result.requiredBytes && !result.writtenCount);
    NOVA_CHECK(memcmp(data, kV04Output, sizeof(kV04Output)) == 0 && data[4] == 0xa5a5a5a5u);
    batch.output = &batch;
    NOVA_CHECK(gApi->batch(&scope, &batch, &result) == NOVA_LANG_INVALID && batch.version == NOVA_LANG_VERSION);
    NOVA_CHECK(gApi->batch(&scope, &batch, nullptr) == NOVA_LANG_INVALID);
    NOVA_CHECK(Probe(scope));

    uint8_t bytes[]{65, 66, 67, 68};
    NovaLangText text{NOVA_LANG_VERSION, sizeof(NovaLangText), scope.id, scope.generation,
                      3, 3, 3, 0, bytes, bytes + 1};
    NovaLangTextResult copied{};
    NOVA_CHECK(gApi->copyUtf8(&scope, &text, &copied) == NOVA_LANG_INVALID);
    NOVA_CHECK(copied.status == NOVA_LANG_INVALID && !copied.requiredBytes && !copied.writtenBytes);
    NOVA_CHECK(memcmp(bytes, "ABCD", 4) == 0);
    text.output = reinterpret_cast<uint8_t*>(&text);
    NOVA_CHECK(gApi->copyUtf8(&scope, &text, &copied) == NOVA_LANG_INVALID && text.version == NOVA_LANG_VERSION);
    text.output = nullptr;
    text.reserved = 1;
    text.capacityBytes = 0;
    NOVA_CHECK(gApi->copyUtf8(&scope, &text, &copied) == NOVA_LANG_INVALID);
    NOVA_CHECK(gApi->copyUtf8(&scope, &text, nullptr) == NOVA_LANG_INVALID);
    return Text(scope, kUtf8Vectors[kRetry]);
}

struct Application {
    RuntimeToken runtime{};
    NovaLangScope session{};
    NovaLangScope lastFrame{};
    NovaLangHaloToken halo{};
    uint32_t frames = 0;
};

bool IsLive(void*, uint32_t slot, uint32_t generation) noexcept {
    return (slot == 7 && generation == 2) || (slot == 9 && generation == 4);
}

struct Events {
    NovaLangRequest active{};
    uint32_t delivered = 0;
    uint32_t settled = 0;
    uint32_t cancelled = 0;
    bool valid = true;
};

// The C callbacks lack a context parameter. Only one session in this test installs hooks.
Events gEvents;

bool IsCurrent(const NovaLangRequest* request) noexcept {
    const NovaLangRequest& active = gEvents.active;
    return request && request->id == active.id && request->generation == active.generation &&
           request->registration == active.registration && request->serial == active.serial;
}

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest* request, uint64_t value) {
    ++gEvents.delivered;
    gEvents.valid = gEvents.valid && IsCurrent(request) && value == kPayload;
    return gEvents.valid ? NOVA_LANG_OK : NOVA_LANG_FAILED;
}

void NOVA_LANG_CALL Settle(const NovaLangRequest* request, uint32_t status) {
    ++gEvents.settled;
    if (status == NOVA_LANG_CANCELLED) {
        ++gEvents.cancelled;
    }
    gEvents.valid = gEvents.valid && IsCurrent(request) && (status == NOVA_LANG_OK || status == NOVA_LANG_CANCELLED);
}

bool StartApp(Application& app, bool callbacks) {
    const RuntimeConfig config{};
    NOVA_CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, app.runtime) == Status::Ok);
    NOVA_CHECK(Start(app.runtime) == Status::Ok);
    const HostHooks hooks{nullptr, IsLive, callbacks ? Deliver : nullptr, callbacks ? Settle : nullptr};
    NOVA_CHECK(Attach(app.runtime, gApi, hooks, app.session) == NOVA_LANG_OK);
    NOVA_CHECK(app.session.id == app.runtime.id && app.session.generation == app.runtime.generation &&
               app.session.registration && !app.session.frameId);
    return Probe(app.session);
}

bool CheckHalo(Application& app, Application& peer) {
    const NovaLangScope& scope = app.session;
    NovaLangHaloDefinition input{UINT64_MAX, UINT64_MAX, 0, 1.0f};
    NovaLangHaloResult result{};
    NOVA_CHECK(gApi->haloCreate(&scope, &input, &app.halo, &result) == NOVA_LANG_INVALID);
    NOVA_CHECK(result.status == NOVA_LANG_INVALID && result.field == 1 && !app.halo.owner);
    input.hasLocalId = 1;
    NOVA_CHECK(gApi->haloCreate(&scope, &input, &app.halo, &result) == NOVA_LANG_OK);
    NOVA_CHECK(result.status == NOVA_LANG_OK && app.halo.owner && app.halo.generation);
    input = {17, 0, 1, 0.5f};
    NOVA_CHECK(gApi->haloCreate(&peer.session, &input, &peer.halo, &result) == NOVA_LANG_OK);
    NOVA_CHECK(peer.halo.owner != app.halo.owner);
    NovaLangHaloDefinition visible{9, 10, 1, 0.75f};
    NOVA_CHECK(gApi->haloRead(&peer.session, &app.halo, &visible, &result) == NOVA_LANG_STALE);
    NOVA_CHECK(result.status == NOVA_LANG_STALE && visible.textureGuid == 9 && visible.opacity == 0.75f);
    NOVA_CHECK(gApi->haloSetOpacity(&scope, &app.halo, 0.25f, &result) == NOVA_LANG_OK);
    NOVA_CHECK(gApi->haloSetOpacity(&scope, &app.halo, 1.5f, &result) == NOVA_LANG_INVALID);
    NOVA_CHECK(result.status == NOVA_LANG_INVALID && result.field == 2);
    NOVA_CHECK(gApi->haloRead(&scope, &app.halo, &visible, &result) == NOVA_LANG_OK && visible.opacity == 1.0f);
    NOVA_CHECK(gApi->haloCommit(&scope, &app.halo, &result) == NOVA_LANG_OK);
    NOVA_CHECK(gApi->haloRead(&scope, &app.halo, &visible, &result) == NOVA_LANG_OK);
    NOVA_CHECK(visible.opacity == 0.25f && visible.textureGuid == UINT64_MAX &&
               visible.localId == UINT64_MAX && visible.hasLocalId == 1);
    NOVA_CHECK(gApi->haloRead(&peer.session, &peer.halo, &visible, &result) == NOVA_LANG_OK);
    NOVA_CHECK(visible.opacity == 0.5f && visible.textureGuid == 17 && !visible.localId && visible.hasLocalId == 1);
    return true;
}

Status Game(void* context, const FrameView& frame) noexcept {
    Application& app = *static_cast<Application*>(context);
    NovaLangScope scope{};
    if (EnterFrame(app.session, frame, scope) != NOVA_LANG_OK) {
        return Status::Failed;
    }
    NovaLangHaloResult result{};
    NovaLangHaloDefinition visible{};
    const bool valid = scope.frameId == frame.token.frameId && scope.registration == app.session.registration &&
                       Probe(app.session, NOVA_LANG_NOT_READY) && Probe(scope) &&
                       gApi->haloRead(&scope, &app.halo, &visible, &result) == NOVA_LANG_OK &&
                       visible.opacity == 0.25f && gEvents.delivered == 1 && gEvents.settled == 2;
    app.lastFrame = scope;
    ++app.frames;
    const uint32_t left = LeaveFrame(scope);
    return valid && left == NOVA_LANG_OK ? Status::Ok : Status::Failed;
}

struct Worker {
    NovaLangScope scope{};
    NovaLangRequest request{};
    bool valid = false;
};

DWORD WINAPI PostFromWorker(void* context) {
    Worker& worker = *static_cast<Worker*>(context);
    worker.valid = Probe(worker.scope, NOVA_LANG_WRONG_THREAD) &&
                   gApi->postCompletion(&worker.request, kPayload) == NOVA_LANG_OK;
    return 0;
}

bool CheckRequests(Application& app, const Application& peer) {
    NovaLangRequest disabled{};
    NOVA_CHECK(gApi->beginRequest(&peer.session, &disabled) == NOVA_LANG_UNSUPPORTED);
    NOVA_CHECK(gApi->beginRequest(&app.session, &gEvents.active) == NOVA_LANG_OK);
    const NovaLangRequest old = gEvents.active;
    NOVA_CHECK(gApi->cancelRequest(&old) == NOVA_LANG_OK);
    NOVA_CHECK(gEvents.valid && gEvents.cancelled == 1 && gEvents.settled == 1 && !gEvents.delivered);
    NOVA_CHECK(gApi->cancelRequest(&old) == NOVA_LANG_STALE);
    NOVA_CHECK(gApi->postCompletion(&old, kPayload) == NOVA_LANG_STALE);
    NOVA_CHECK(gApi->beginRequest(&app.session, &gEvents.active) == NOVA_LANG_OK);
    NovaLangRequest invalid = gEvents.active;
    invalid.serial ^= UINT64_C(1) << 32;
    NOVA_CHECK(gApi->postCompletion(&invalid, kPayload) == NOVA_LANG_STALE);
    invalid = gEvents.active;
    invalid.registration ^= UINT64_C(1) << 32;
    NOVA_CHECK(gApi->cancelRequest(&invalid) == NOVA_LANG_STALE);
    Worker worker{app.session, gEvents.active};
    HANDLE thread = CreateThread(nullptr, 0, PostFromWorker, &worker, 0, nullptr);
    NOVA_CHECK(thread != nullptr);
    const DWORD joined = WaitForSingleObject(thread, INFINITE);
    NOVA_CHECK(CloseHandle(thread) && joined == WAIT_OBJECT_0 && worker.valid);
    NOVA_CHECK(gApi->postCompletion(&gEvents.active, 0) == NOVA_LANG_CONFLICT);
    NOVA_CHECK(Probe(app.session) && !gEvents.delivered);
    FrameReport report{};
    NOVA_CHECK(RunHeadlessFrame(app.runtime, {100, true}, {&app, Game}, report) == Status::Ok);
    NOVA_CHECK(report.entered && report.closed && !report.submitted && app.frames == 1);
    NOVA_CHECK(gEvents.valid && gEvents.delivered == 1 && gEvents.settled == 2 && gEvents.cancelled == 1);
    NOVA_CHECK(gApi->postCompletion(&gEvents.active, 0) == NOVA_LANG_STALE);
    NOVA_CHECK(Probe(app.lastFrame, NOVA_LANG_STALE) && Probe(app.session));
    return true;
}

bool CloseApp(Application& app) {
    const NovaLangScope old = app.session;
    NOVA_CHECK(Quiesce(old) == NOVA_LANG_OK);
    NOVA_CHECK(Probe(old, NOVA_LANG_NOT_READY));
    NovaLangRequest request{};
    NOVA_CHECK(gApi->beginRequest(&old, &request) == NOVA_LANG_CANCELLED);
    NOVA_CHECK(Detach(app.session) == NOVA_LANG_CONFLICT && app.session.registration == old.registration);
    NovaLangHaloResult result{};
    NOVA_CHECK(gApi->haloDestroy(&app.session, &app.halo, &result) == NOVA_LANG_OK);
    NOVA_CHECK(Detach(app.session) == NOVA_LANG_OK && !app.session.registration && !app.session.id);
    NOVA_CHECK(Probe(old, NOVA_LANG_STALE));
    NOVA_CHECK(RequestStop(app.runtime) == Status::Ok && Pump(app.runtime) == Status::Ok);
    RuntimeFailures failures{};
    NOVA_CHECK(QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
    NOVA_CHECK(failures.first.point == FailurePoint::None && failures.cleanup == Status::Ok);
    NOVA_CHECK(Release(app.runtime) == Status::Ok);
    return true;
}

bool Exercise() {
    Application app{};
    Application peer{};
    NOVA_CHECK(Bind() && StartApp(app, true) && StartApp(peer, false));
    NOVA_CHECK(CheckTransport(app.session) && CheckHalo(app, peer));
    NovaLangScope stale = app.session;
    stale.registration ^= UINT64_C(1) << 32;
    NOVA_CHECK(Probe(stale, NOVA_LANG_STALE) && Probe(app.session));
    NOVA_CHECK(CheckRequests(app, peer));
    NOVA_CHECK(CloseApp(app) && Probe(peer.session) && CloseApp(peer));
    printf("installed-language build=%s V04=%u utf8=%zu delivered=%u settled=%u cancelled=%u cleanup=ok\n",
           NOVA_LANG_BUILD_ID, kVectorCount, sizeof(kUtf8Vectors) / sizeof(kUtf8Vectors[0]),
           gEvents.delivered, gEvents.settled, gEvents.cancelled);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || strcmp(argv[1], NOVA_LANG_BUILD_ID) != 0) {
        fprintf(stderr, "language consumer BuildId mismatch before binding\n");
        return 2;
    }
    return Exercise() ? 0 : 1;
}
