#include "presentation/property/live_properties.hpp"
#include <float.h>
#include <math.h>
#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::runtime2d::internal;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); return false; } } while (false)

tween::PropertyBindingKey Key(EntityRef ref, uint32_t field) noexcept {
    tween::PropertyBindingKey key{};
    key.target = {ref.local.raw, 7u, ref.world};
    key.layoutGeneration = 1u;
    key.fieldId = field;
    return key;
}

tween::PropertyWriteItem Write(EntityRef ref, uint32_t field, float value) noexcept {
    tween::PropertyWriteItem item{};
    item.binding = Key(ref, field);
    item.value = tween::PropertyValue::Scalar(value);
    item.absoluteBase = item.value;
    return item;
}

bool CheckTree(HeapAllocator& heap) noexcept {
    const auto alloc = heap.Context();
    scene::ComponentRegistry registry(alloc);
    scene::PresentationScene scene(PackWorld(2u, 41u), 192u, registry, alloc);
    CHECK(scene.Initialize().IsOk());
    const auto parent = scene.SpawnEntity({1u, 1u}, Transform2D::Identity());
    CHECK(parent.IsOk());
    const auto root = parent.Value();
    Array<scene::SceneCommand> cmds(alloc);
    constexpr uint32_t kSiblings = 160u;
    CHECK(cmds.Reserve(2u * kSiblings));
    for (uint32_t i = 1u; i <= kSiblings; ++i) {
        Transform2D local = Transform2D::Identity();
        local.m02 = 2.0f;
        CHECK(cmds.TryPushBack(scene::SceneCommand::MakeSpawn(alloc, {2u, i}, i, local, i)));
        CHECK(cmds.TryPushBack(scene::SceneCommand::MakeSetParentTemp(alloc, i, root, 0u, false)));
    }
    scene::BatchCommitReceipt batch(alloc);
    CHECK(scene.CommitBatch(cmds.AsSpan(), &batch).IsOk());
    LiveTweenPropertyBridge bridge;
    bridge.Bind(scene);
    const uint64_t version = scene.CommitVersion();
    const uint64_t topology = scene.TopologyVersion();
    const auto initialAllocs = heap.TotalAllocationCount();
    tween::PropertyWriteItem values[] = {Write(root, 1u, 10.0f), Write(root, 2u, 20.0f),
                                          Write(root, 3u, 0.5f), Write(root, 4u, 0.25f),
                                          Write(root, 5u, -1.0f), Write(root, 6u, 2.0f),
                                          Write(root, 7u, 3.0f), Write(root, 10u, 2.0f)};
    CHECK(bridge.ApplyWrites({values, 8u}) == ErrorCode::Ok);
    CHECK(scene.CommitVersion() == version + 1u && scene.TopologyVersion() == topology);
    Transform2D offset = Transform2D::Identity();
    offset.m02 = 4.0f;
    offset.m12 = -1.0f;
    presentation::sprites::SpriteDrawRequest draw{};
    for (uint32_t i = 1u; i <= kSiblings; ++i) {
        const EntityRef child = batch.FindEntity(i);
        CHECK(child.local.IsValid());
        CHECK(ResolveSpritePose(scene, {child, offset}, draw));
        CHECK(draw.style.visible && draw.style.colorRgba == UINT32_C(0x80ff0040));
        CHECK(draw.worldTransform.m02 == 28.0f && draw.worldTransform.m12 == 18.0f);
        tween::PropertyValue actual{};
        CHECK(bridge.ReadAbsolute(Key(child, 1u), actual) == ErrorCode::Ok && actual.c[0] == 2.0f);
    }

    // A bad tail must not publish the valid prefix. Check world, generation, layout,
    // numeric overflow in a descendant, and repeated writes during undo.
    const auto committed = scene.CommitVersion();
    tween::PropertyWriteItem bad[] = {Write(root, 1u, -30.0f), Write(root, 1u, 15.0f), Write(root, 2u, 7.0f)};
    bad[2].binding.target.leaseGeneration = PackWorld(2u, 42u);
    CHECK(bridge.ApplyWrites({bad, 3u}) == ErrorCode::StaleLease);
    bad[2] = Write(root, 11u, 0.0f);
    CHECK(bridge.ApplyWrites({bad, 3u}) == ErrorCode::VersionMismatch);
    bad[2] = Write(root, 2u, 0.0f);
    ++bad[2].binding.layoutGeneration;
    CHECK(bridge.ApplyWrites({bad, 3u}) == ErrorCode::VersionMismatch);
    bad[2] = Write(root, 3u, NAN);
    CHECK(bridge.ApplyWrites({bad, 3u}) == ErrorCode::InvalidArgument);
    bad[2] = Write(root, 7u, FLT_MAX);
    CHECK(bridge.ApplyWrites({bad, 3u}) == ErrorCode::InvalidArgument);
    CHECK(scene.CommitVersion() == committed);
    CHECK(scene.GetNode(root)->local.m02 == 10.0f && scene.GetNode(root)->worldMatrix.m00 == 3.0f);
    CHECK(ResolveSpritePose(scene, {batch.FindEntity(1u), offset}, draw) && draw.worldTransform.m02 == 28.0f);
    CHECK(heap.TotalAllocationCount() == initialAllocs);

    const auto hide = scene::SceneCommand::MakeSetVisible(alloc, root, false);
    CHECK(scene.CommitBatch({&hide, 1u}).IsOk());
    CHECK(ResolveSpritePose(scene, {batch.FindEntity(1u), offset}, draw) && !draw.style.visible);
    const EntityRef retired = batch.FindEntity(1u);
    const auto destroy = scene::SceneCommand::MakeDestroy(alloc, retired);
    CHECK(scene.CommitBatch({&destroy, 1u}).IsOk());
    const auto replacement = scene.SpawnEntity({3u, 1u});
    CHECK(replacement.IsOk() && replacement.Value() != retired);
    CHECK(bridge.ValidateTarget(Key(retired, 1u)) == ErrorCode::StaleLease);
    CHECK(!ResolveSpritePose(scene, {retired, offset}, draw) && !draw.style.visible);
    // This used to exhaust a fixed table of all historical bindings at the 65th target.
    for (uint32_t i = 2u; i <= kSiblings; ++i) {
        const auto item = Write(batch.FindEntity(i), 1u, static_cast<float>(i));
        CHECK(bridge.ApplyWrites({&item, 1u}) == ErrorCode::Ok);
        CHECK(scene.GetNode(batch.FindEntity(i))->local.m02 == static_cast<float>(i));
    }
    bridge.Reset();
    CHECK(bridge.ValidateTarget(Key(root, 1u)) == ErrorCode::StaleLease);
    return true;
}

struct Notifications final : tween::INotificationSink {
    uint32_t starts = 0u;
    uint32_t completions = 0u;
    ErrorCode OnTweenNotification(const tween::NotificationEvent& event) noexcept override {
        if (event.kind == tween::NotificationKind::OnStart) ++starts;
        if (event.kind == tween::NotificationKind::OnComplete) ++completions;
        return ErrorCode::Ok;
    }
};

bool CheckRetry(HeapAllocator& heap) noexcept {
    using namespace tween;
    const auto alloc = heap.Context();
    scene::ComponentRegistry registry(alloc);
    scene::PresentationScene scene(PackWorld(1u, 19u), 2u, registry, alloc);
    CHECK(scene.Initialize().IsOk());
    const auto target = scene.SpawnEntity({1u, 2u});
    Transform2D local = Transform2D::Identity();
    local.m02 = 2.0f;
    const auto child = scene.SpawnEntity({1u, 3u}, local);
    CHECK(target.IsOk() && child.IsOk());
    const auto attach = scene::SceneCommand::MakeSetParent(alloc, child.Value(), target.Value(), false);
    CHECK(scene.CommitBatch({&attach, 1u}).IsOk());
    LiveTweenPropertyBridge bridge;
    bridge.Bind(scene);
    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.worldKey = scene.World();
    cfg.maxRoots = 4u;
    cfg.maxSegments = cfg.maxBindings = cfg.maxCommandsPerQueue = cfg.maxWritesPerStep = 16u;
    cfg.maxRequestReceipts = cfg.maxEventsPerPlan = cfg.maxNotificationsPerStep = 32u;
    CHECK(engine.Initialize(cfg, alloc).IsOk());
    const auto key = Key(target.Value(), 7u);
    TweenPlanBuilder builder(alloc, TimeDomain::WorldVisual, LoopMode::Once, 1u);
    // The endpoint fits in float, but composing it with the child's offset does not.
    CHECK(builder.Append(TweenSegmentSpec::FromTo(key, PropertyValue::Scalar(1.0f),
          PropertyValue::Scalar(FLT_MAX * 0.75f), MillisecondsToNs(100), EaseType::Linear, 0)).IsOk());
    TweenPlan plan(alloc);
    CHECK(builder.Seal(PlanLimits{}, plan).IsOk());
    SubmitOptions options{};
    options.ownerTarget = key.target;
    options.scopeId = 1u;
    options.onStartTag = 1u;
    options.onCompleteTag = 2u;
    const auto ticket = engine.Submit(plan, options);
    CHECK(ticket.IsOk());
    Notifications sink{};
    StepClock clock{};
    clock.worldKey = scene.World();
    clock.updateSequence = 1u;
    clock.visualDtNs = MillisecondsToNs(100);
    CHECK(engine.Step(clock, bridge, &sink).error.IsOk());
    const auto resolved = engine.Resolve(ticket.Value());
    CHECK(resolved.status == ResolveStatus::Succeeded && sink.starts == 1u);
    ++clock.updateSequence;
    const auto previous = scene.CommitVersion();
    const auto retained = heap.TotalAllocationCount();
    for (uint32_t attempt = 0u; attempt < 2u; ++attempt) {
        const auto status = engine.Step(clock, bridge, &sink);
        CHECK(status.error.code == ErrorCode::InvalidArgument);
        const auto state = engine.Inspect(resolved.handle);
        CHECK(state.IsOk() && state.Value().totalTimeNs == 0 && state.Value().lastUpdateSequence == 1u);
        CHECK(scene.CommitVersion() == previous && scene.GetNode(child.Value())->worldMatrix.m02 == 2.0f);
        CHECK(sink.completions == 0u && engine.Stats().totalCompleted == 0u);
    }
    CHECK(heap.TotalAllocationCount() == retained);
    local.m02 = 0.5f;
    const auto repair = scene::SceneCommand::MakeSetLocal(alloc, child.Value(), local);
    CHECK(scene.CommitBatch({&repair, 1u}).IsOk());
    const auto accepted = engine.Step(clock, bridge, &sink);
    CHECK(accepted.error.IsOk() && accepted.retiredRoots == 1u && accepted.writtenProperties == 1u);
    CHECK(sink.starts == 1u && sink.completions == 1u && engine.Stats().totalCompleted == 1u);
    CHECK(scene.GetNode(child.Value())->worldMatrix.m02 == FLT_MAX * 0.375f);
    CHECK(engine.Step(clock, bridge, &sink).skippedDuplicateSequence && sink.completions == 1u);
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!CheckTree(heap) || !CheckRetry(heap)) return 1;
    if (heap.ActiveBytes() || heap.ActiveCount() || heap.InvalidDeallocationCount()) return 2;
    puts("PASS live tween: 160 siblings, 159 bindings, atomic failure/retry, sprites, no leaks");
    return 0;
}
