#include "mock_language.hpp"
#include <stdio.h>
using namespace nova;
using namespace nova::script;

#define CHECK(...) do { if (!(__VA_ARGS__)) { \
    fprintf(stderr, "VM failed at %d: %s\n", __LINE__, #__VA_ARGS__); return false; } } while (false)

bool TestVM(ScriptServer& server, WorldManager& worlds) {
    MockLanguage mock;
    MockLanguage duplicateName(8);
    ScriptDiagnostic diagnostic{};
    auto* original = server.Find(1);
    CHECK(original && mock.Initialize() && server.Register(mock));
    CHECK(server.Register(duplicateName).Code() == ErrorCode::AlreadyExists);
    CHECK(!server.Find(8) && server.Find(1) == original && server.Find(2) == &mock);
    CHECK(server.Register(*original).Code() == ErrorCode::AlreadyExists);
    CHECK(server.Find(1) == original && server.Find(2) == &mock);
    printf("PASS VM-01 daScript+c99-mock duplicate rollback\n");
    auto key = worlds.Create();
    CHECK(key);
    auto* world = worlds.Find(key.Value());
    auto first = world->Spawn({1, 1});
    auto second = world->Spawn({1, 2});
    CHECK(first && second);
    const EntityRef sender{key.Value(), first.Value()};
    const EntityRef receiver{key.Value(), second.Value()};
    {
        ScriptGroup group(server, worlds, key.Value());
        ScriptAsset asset{12, 2, "res://score.mock", {}, {42, 1, {{7, 0, Observe | Save}}}};
        asset.source = "unsupported";
        CHECK(group.Load(asset, diagnostic).Code() == ErrorCode::IncompatibleContent);
        asset.source = {};
        CHECK(group.Load(asset, diagnostic));
        auto a = group.Attach(sender);
        auto b = group.Attach(receiver);
        CHECK(a && b);
        auto* left = group.Resolve(a.Value());
        auto* right = group.Resolve(b.Value());
        CHECK(left && right && &left->Program() == &right->Program());
        auto score = left->Call(6, diagnostic);
        CHECK(score && score.Value() == 6 && right->State().fields[0].value == 0);
        CHECK(group.Connect(sender, 22, b.Value(), {kHit, Kind::Opaque}).Code() == ErrorCode::InvalidArgument);
        CHECK(group.Connect(sender, 22, b.Value(), {}));
        CHECK(group.Connect(sender, 22, b.Value(), {}).Code() == ErrorCode::AlreadyExists);
        CHECK(group.Emit(sender, 22, Kind::Opaque, 9, diagnostic).Code() == ErrorCode::InvalidArgument);
        auto emitted = group.Emit(sender, 22, Kind::Int32, 3, diagnostic);
        CHECK(emitted && emitted.Value() == 1 && right->State().fields[0].value == 3);
        CHECK(left->State().fields[0].value == 6);
        CHECK(group.Detach(b.Value()) && !group.Resolve(b.Value()));
        auto rebound = group.Attach(receiver);
        CHECK(rebound && rebound.Value().index == b.Value().index && rebound.Value() != b.Value());
        CHECK(!group.ConnectionCount() && group.Connect(sender, 22, rebound.Value(), {}));
        CHECK(world->Destroy(receiver) && world->Commit());
        CHECK(group.Resolve(rebound.Value())->Call(4, diagnostic).Code() == ErrorCode::InvalidHandle);
        emitted = group.Emit(sender, 22, Kind::Int32, 12, diagnostic);
        CHECK(emitted && !emitted.Value() && !group.ConnectionCount());
        CHECK(worlds.Stop(key.Value()));
        CHECK(left->Call(4, diagnostic).Code() == ErrorCode::InvalidHandle);
        CHECK(left->State().fields[0].value == 6);
    }
    CHECK(!mock.Outstanding() && server.Unregister(mock.Id()) && !server.Find(mock.Id()));
    printf("PASS VM-03 independent fields, expired entity/world, C99 unload\n");
    printf("PASS VM-04 typed dispatch, stale generation and receiver removed\n");

    ScriptStateBlock data{42, 3, {{17, -4, Observe}, {7, 13, Save}, {99, 112, 0}}};
    ScriptSnapshot image;
    CHECK(Capture(data, image) && image.count == 2 && image.entries[0].id == 7);
    ScriptStateBlock copy{42, 3, {{7, 0, Save}, {17, 0, Observe}, {99, 2, 0}}};
    CHECK(Restore(image, copy) && copy.fields[0].value == 13 && copy.fields[1].value == -4 && copy.fields[2].value == 2);
    ScriptSnapshot roundtrip;
    CHECK(Capture(copy, roundtrip) && image == roundtrip);
    data.fields[1].kind = Kind::Opaque;
    auto unsupported = Capture(data, roundtrip);
    CHECK(unsupported.Code() == ErrorCode::IncompatibleContent && unsupported.GetError().position == 7);
    CHECK(roundtrip == image);
    roundtrip.entries[0].value = 77;
    roundtrip.entries[1].id = 7;
    CHECK(!Restore(roundtrip, copy) && copy.fields[0].value == 13);
    printf("PASS VM-05 stable IDs 7,17 roundtrip and atomic rejection\n");
    return true;
}
