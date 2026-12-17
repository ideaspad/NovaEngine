// Private daScript glue. Only locally authored, digest-checked probe programs
// use this ABI. This experiment is not a sandbox for untrusted remote code.
#include "../restore/restore_host_module.hpp"
#include "nova_embedded_builtin_das.h"
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova::restore_probe;
using namespace nova::restore_probe::detail;
struct World {
    das::ModuleGroup modules;
    das::ProgramPtr program;
    das::Context* context = nullptr;
    das::SimFunction* entry = nullptr;
    HostState state{};
    char source[16385]{};
    ~World() { delete context; }

    bool Compile(const char* text) {
        const size_t len = strlen(text);
        if (!len || len >= sizeof(source)) {
            return false;
        }
        memcpy(source, text, len + 1);
        auto files = das::make_smart<das::FsFileAccess>();
        files->setFileInfo("./daslib/builtin.das", das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
        files->setFileInfo("play.das", das::FileInfoPtr(new das::TextFileInfo(source, uint32_t(len), false)));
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
            return false;
        }
        context = new das::Context(program->getContextStackSize());
        if (!das::simulateProgram(program, *context, log)) {
            return false;
        }
        entry = context->findFunction("step_host_a");
        return entry != nullptr;
    }
};
World* world;
bool initialized;
} // namespace

extern "C" int source_load(const char* text) {
    World* candidate = nullptr;
    const auto events = g_events;
    try {
        if (!initialized) {
            g_bindings = {&DefaultScoreEventSink, &g_events};
            das::setDasRoot(".");
            NEED_MODULE(Module_BuiltIn);
            NEED_FUSION;
            NEED_MODULE(Module_NovaHost);
            das::Module::Initialize();
            initialized = true;
        }
        candidate = new World;
        if (candidate->Compile(text)) {
            delete world;
            world = candidate;
            g_events = {};
            return 0;
        }
    } catch (...) {
        fprintf(stderr, "source load failed\n");
    }
    delete candidate;
    g_events = events;
    return -11;
}

extern "C" int nova_reset() {
    if (!world) {
        return kNotReady;
    }
    world->state = {};
    g_events = {};
    return 0;
}

extern "C" int nova_read(int field) {
    if (!world) {
        return kNotReady;
    }
    const auto& s = world->state;
    const int fields[] = {s.tick, s.score, s.x, s.y, s.actionSeq, s.events, s.reserved};
    return field >= 0 && field <= 6 ? fields[field] : kUnknownField;
}

extern "C" int nova_step(int tick, int clicks) {
    if (!world) {
        return kNotReady;
    }
    if (tick != world->state.tick + 1) {
        return kBadTick;
    }
    if (tick > 3600 || clicks < 0 || clicks > 32) {
        return kLimit;
    }
    auto next = world->state;
    const auto prev = g_events;
    try {
        vec4f args[] = {das::cast<HostState*>::from(&next), das::cast<int>::from(tick), das::cast<int>::from(clicks)};
        const int rc = das::cast<int>::to(world->context->evalWithCatch(world->entry, args));
        if (!world->context->getException() && !rc && next.tick == tick && next.events == g_events.count - prev.count) {
            world->state = next;
            return 0;
        }
    } catch (...) {
        fprintf(stderr, "tick failed\n");
    }
    world->context->restart();
    g_events = prev;
    return kScriptPanic;
}

extern "C" int nova_event_count() { return g_events.count; }
extern "C" int nova_shutdown() {
    delete world;
    world = nullptr;
    if (initialized) {
        das::Module::Shutdown();
        initialized = false;
    }
    return 0;
}
