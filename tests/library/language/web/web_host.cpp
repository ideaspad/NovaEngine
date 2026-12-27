#include <nova/language_host.hpp>

#include "vectors.h"

#include <stdint.h>
#include <stdio.h>

namespace {
using namespace nova;

struct App {
    NovaLangGame table{};
    RuntimeToken runtime{};
    NovaLangScope session{};
    uint32_t frames = 0;
    bool started = false;
};

bool IsLive(void*, uint32_t slot, uint32_t generation) noexcept {
    return (slot == 7 && generation == 2) || (slot == 9 && generation == 4);
}

Status Frame(void* context, const FrameView& view) noexcept {
    App& app = *static_cast<App*>(context);
    NovaLangScope frame{};
    const uint32_t entered = language::EnterFrame(app.session, view, frame);
    if (entered != NOVA_LANG_OK) {
        return language::ToRuntime(entered);
    }
    ++app.frames;
    const uint32_t result = app.table.frame(&frame, view.monotonicNs, view.elapsedNs);
    const uint32_t left = language::LeaveFrame(frame);
    return language::ToRuntime(result != NOVA_LANG_OK ? result : left);
}

uint32_t Run(App& app) noexcept {
    const language::HostHooks hooks{nullptr, IsLive, app.table.deliver, app.table.settle};
    if (Start(app.runtime) != Status::Ok || SetFocus(app.runtime, true) != Status::Ok ||
        language::Attach(app.runtime, app.table.api, hooks, app.session) != NOVA_LANG_OK) {
        return 11;
    }
    app.started = true;
    if (app.table.start(&app.session) != NOVA_LANG_OK) {
        return 12;
    }
    FrameReport report{};
    const Status result = RunHeadlessFrame(app.runtime, {100, true}, {&app, Frame}, report);
    if (!report.entered || !report.closed || report.submitted || report.token.runtime != app.runtime ||
        !report.token.frameId || app.frames != 1) {
        return 13;
    }
    return result == Status::Ok ? 0 : 14;
}

bool Close(App& app) noexcept {
    if (app.session.registration) {
        uint32_t status = language::Quiesce(app.session);
        if (status == NOVA_LANG_PENDING) {
            if (Pump(app.runtime) != Status::Ok) {
                return false;
            }
            status = language::Quiesce(app.session);
        }
        if (status != NOVA_LANG_OK || (app.started && app.table.stop(&app.session) != NOVA_LANG_OK) ||
            language::Detach(app.session) != NOVA_LANG_OK || app.session.registration) {
            return false;
        }
    }
    RuntimeInfo info{};
    RuntimeFailures failures{};
    const Status requested = RequestStop(app.runtime);
    const Status pumped = Pump(app.runtime);
    const Status queried = QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures);
    if (QueryRuntime(app.runtime, info) != Status::Ok || info.state != RuntimeState::Stopped) {
        return false;
    }
    const Status released = Release(app.runtime);
    return requested == Status::Ok && pumped == Status::Ok && queried == Status::Ok && failures.token == app.runtime &&
           failures.cancel == Status::Ok && failures.drain == Status::Ok && failures.cleanup == Status::Ok &&
           released == Status::Ok && QueryRuntime(app.runtime, info) == Status::Stale;
}
} // namespace

extern "C" void* NovaWebBinder() noexcept {
    static_assert(sizeof(void*) == sizeof(NovaLangBindFn));
    return reinterpret_cast<void*>(&NovaLangBind);
}

// The Mono wasm interpreter emits dispatch entries for typed imports. This
// operation also checks that a missing token fails before an application exists.
extern "C" uint32_t NovaWebOpacity(void* scope, void* token, float value, void* out) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    const uint32_t count = NovaLangLayout(words, NOVA_LANG_WORD_COUNT);
    const NovaLangApi* api = nullptr;
    uint32_t badWord = UINT32_MAX;
    const uint32_t status = NovaLangBind(words, count, &api, &badWord);
    if (status != NOVA_LANG_OK || !api || !api->haloSetOpacity) {
        return NOVA_LANG_INCOMPATIBLE;
    }
    return api->haloSetOpacity(static_cast<const NovaLangScope*>(scope), static_cast<const NovaLangHaloToken*>(token),
                               value, static_cast<NovaLangHaloResult*>(out));
}

// Browser-wasm marshals nint as void*. Only the trusted local game supplies
// this address. Invoke it with the SDK-generated NovaLangEntryFn signature.
extern "C" uint32_t NovaWebRun(void* address) noexcept {
    static_assert(sizeof(void*) == 4);
    // Only one application runs on this thread. On failed cleanup keep its
    // ownership and callback storage intact, refusing subsequent starts.
    static App app{};
    if (app.runtime.id) {
        return 16;
    }
    if (!address) {
        return 1;
    }
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    const uint32_t count = NovaLangLayout(words, NOVA_LANG_WORD_COUNT);
    const NovaLangApi* api = nullptr;
    uint32_t badWord = UINT32_MAX;
    if (NovaLangBind(words, count, &api, &badWord) != NOVA_LANG_OK || !api) {
        return 2;
    }

    const NovaLangEntryFn enter = reinterpret_cast<NovaLangEntryFn>(address);
    NovaLangGame table{};
    if (enter(&NovaLangBind, &table) != NOVA_LANG_OK) {
        return 3;
    }
    if (table.version != NOVA_LANG_VERSION || table.bytes != sizeof(table) || table.api != api || !table.start ||
        !table.frame || !table.stop || !table.deliver || !table.settle) {
        return 4;
    }

    const nova::RuntimeConfig config{};
    if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, app.runtime) != nova::Status::Ok) {
        return 10;
    }
    app.table = table;
    const uint32_t status = Run(app);
    const bool cleaned = Close(app);
    printf("WEB slot=%u generation=%u status=%u frames=%u closed=%d\n", app.runtime.id, app.runtime.generation, status,
           app.frames, cleaned);
    if (!cleaned) {
        return 15;
    }
    app = {};
    return status;
}

// Use exactly the Windows C# game's 22 rows. Only the negative run modifies
// one expected field in the last row, after the native compiler has interpreted it.
extern "C" uint32_t NovaWebVectors(uint32_t bad) noexcept {
    FILE* file = fopen("/vectors.txt", "wb");
    if (!file) {
        return 1;
    }
    constexpr size_t count = sizeof(kV04Vectors) / sizeof(kV04Vectors[0]);
    static_assert(count == 22);
    for (size_t i = 0; i < count; ++i) {
        const V04Vector& item = kV04Vectors[i];
        fprintf(file, "%u %u %u %u %u", item.count, item.stride, item.readable, item.capacity, item.mutation);
        for (uint32_t value : item.input) {
            fprintf(file, " %u", value);
        }
        fprintf(file, " %u %u %u\n", item.expected.status, item.expected.requiredBytes,
                item.expected.writtenCount + (i + 1 == count ? bad : 0));
    }
    const bool failed = ferror(file) != 0;
    return fclose(file) == 0 && !failed ? 0 : 2;
}
