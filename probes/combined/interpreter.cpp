// Private daScript glue. Only locally authored, digest-checked probe programs
// use this ABI. This experiment is not a sandbox for untrusted remote code.
#include "../restore/restore_host_module.hpp"
#include "nova_embedded_builtin_das.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova::restore_probe;
using namespace nova::restore_probe::detail;

constexpr size_t kMaxSourceBytes = 16384u;

struct World {
    das::ModuleGroup modules;
    das::ProgramPtr program;
    das::Context* context = nullptr;
    das::SimFunction* entry = nullptr;
    HostState state{};
    char source[kMaxSourceBytes + 1u]{};

    World() = default;
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    World(World&&) = delete;
    World& operator=(World&&) = delete;

    ~World() {
        delete context;
        context = nullptr;
        entry = nullptr;
    }

    bool Compile(const char* text) {
        if (!text || kNovaBuiltinDasLen == 0u) {
            return false;
        }
        const size_t len = strnlen(text, kMaxSourceBytes + 1u);
        if (len == 0u || len > kMaxSourceBytes || len > size_t(UINT32_MAX)) {
            return false;
        }
        if (context) {
            delete context;
            context = nullptr;
        }
        entry = nullptr;
        program = nullptr;
        memcpy(source, text, len);
        source[len] = '\0';

        auto files = das::make_smart<das::FsFileAccess>();
        if (!files) {
            return false;
        }
        files->setFileInfo(
            "./daslib/builtin.das",
            das::FileInfoPtr(new das::TextFileInfo(
                reinterpret_cast<const char*>(kNovaBuiltinDasBytes),
                kNovaBuiltinDasLen,
                false)));
        files->setFileInfo(
            "play.das",
            das::FileInfoPtr(new das::TextFileInfo(source, uint32_t(len), false)));

        das::CodeOfPolicies policy;
        policy.no_unsafe = true;
        policy.no_global_variables = true;
        policy.no_init = true;
        policy.stack = 65536;
        policy.max_heap_allocated = 4194304;
        policy.max_string_heap_allocated = 524288;
        policy.version_2_syntax = true;

        das::TextWriter log;
        program = das::compileDaScript("play.das", files, log, modules, policy);
        if (!program || program->failed()) {
            if (program) {
                for (const auto& e : program->errors) {
                    fprintf(stderr, "compile: %s\n", e.what.c_str());
                }
            }
            program = nullptr;
            return false;
        }
        context = new das::Context(program->getContextStackSize());
        if (!das::simulateProgram(program, *context, log)) {
            delete context;
            context = nullptr;
            program = nullptr;
            return false;
        }
        entry = context->findFunction("step_host_a");
        if (!entry) {
            delete context;
            context = nullptr;
            program = nullptr;
            return false;
        }
        return true;
    }
};

World* world = nullptr;
bool initialized = false;
} // namespace

extern "C" int source_load(const char* text) {
    if (!text) {
        return nova::script_probe::kScriptCompileFailed;
    }
    World* candidate = nullptr;
    const auto prevEvents = g_events;
    const auto prevBindings = g_bindings;
    try {
        if (!initialized) {
            g_bindings = {&DefaultScoreEventSink, &g_events};
            if (ValidateBindings(g_bindings) != kOk) {
                g_bindings = prevBindings;
                return kMissingBinding;
            }
            das::setDasRoot(".");
            NEED_MODULE(Module_BuiltIn);
            NEED_FUSION;
            NEED_MODULE(Module_NovaHost);
            das::Module::Initialize();
            initialized = true;
        } else {
            g_bindings = {&DefaultScoreEventSink, &g_events};
        }
        candidate = new World;
        if (candidate->Compile(text)) {
            delete world;
            world = candidate;
            g_events = {};
            return kOk;
        }
    } catch (...) {
        fprintf(stderr, "source load failed\n");
    }
    delete candidate;
    g_events = prevEvents;
    g_bindings = prevBindings;
    return nova::script_probe::kScriptCompileFailed;
}

extern "C" int nova_reset() {
    if (!world) {
        return kNotReady;
    }
    world->state = {};
    g_events = {};
    return kOk;
}

extern "C" int nova_read(int field) {
    if (!world) {
        return kNotReady;
    }
    const auto& s = world->state;
    const int32_t fields[] = {s.tick, s.score, s.x, s.y, s.actionSeq, s.events, s.reserved};
    constexpr int kFieldCount = int(sizeof(fields) / sizeof(fields[0]));
    return (field >= 0 && field < kFieldCount) ? int(fields[field]) : kUnknownField;
}

extern "C" int nova_step(int tick, int clicks) {
    if (!world || !world->context || !world->entry) {
        return kNotReady;
    }
    if (world->state.tick < 0 || world->state.tick == INT32_MAX || tick != world->state.tick + 1) {
        return kBadTick;
    }
    if (tick > nova::script_probe::kMaxTicks || clicks < 0 || clicks > nova::script_probe::kMaxClicksPerTick) {
        return kLimit;
    }
    auto next = world->state;
    const auto prev = g_events;
    try {
        vec4f args[] = {
            das::cast<HostState*>::from(&next),
            das::cast<int>::from(tick),
            das::cast<int>::from(clicks),
        };
        const int rc = das::cast<int>::to(world->context->evalWithCatch(world->entry, args));
        const int64_t eventDelta = int64_t(g_events.count) - int64_t(prev.count);
        if (!world->context->getException() && rc == 0 && next.tick == tick &&
            g_events.count >= prev.count && eventDelta == int64_t(next.events)) {
            world->state = next;
            return kOk;
        }
    } catch (...) {
        fprintf(stderr, "tick failed\n");
    }
    try {
        world->context->restart();
    } catch (...) {
        fprintf(stderr, "context restart failed\n");
    }
    g_events = prev;
    return kScriptPanic;
}

extern "C" int nova_event_count() { return int(g_events.count); }

extern "C" int nova_shutdown() {
    delete world;
    world = nullptr;
    if (initialized) {
        das::Module::Shutdown();
        initialized = false;
    }
    g_events = {};
    g_bindings = {};
    return kOk;
}
