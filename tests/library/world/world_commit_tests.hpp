#pragma once

// Included by the stress harness to exercise its public-only Tag and Sprite
// providers, including provider retirement, resource leases and CRT accounting.
bool TestCommitEdits() noexcept {
    WorldHost host{};
    CHECK(host.StartHost());
    Store& store = host.GetStore();
    WorldRef world{};
    OK_OUT(OpenWorld(store, world));
    Edit edit{};
    Draft a{}, b{}, owner{}, target{}, draft{};
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageCollection(store, edit, 1, a));
    OK_OUT(StageCollection(store, edit, 2, b));
    OK_OUT(StageEntity(store, edit, {{{}, a}}, owner));
    OK_OUT(StageEntity(store, edit, {{{}, b}}, target));
    const Field link{1, FieldKind::Entity, 0, {}, {{}, target}};
    OK_OUT(StageComponent(store, edit, {{{}, owner}, kTagType, 1, &link, 1}, draft));
    OK_OUT(StageComponent(store, edit, {{{}, owner}, kSpriteType, 2}, draft));
    Published rows[6]{};
    uint32_t required = 0;
    OK_OUT(Commit(store, edit, rows, 6, required));
    CHECK(required == 6);
    const EntityRef source = rows[2].entity;
    const EntityRef expired = rows[3].entity;
    const ComponentRef tag = rows[4].component;
    const ComponentRef sprite = rows[5].component;
    const auto code = [](uint32_t value) noexcept { return Field{2, FieldKind::UInt32, 0, {}, {}, value}; };
    const auto checkTag = [&](EntityRef expected, uint32_t value) noexcept {
        ComponentView view{};
        OK_OUT(ReadComponent(store, tag, view));
        bool foundLink = false;
        bool foundCode = false;
        for (uint32_t i = 0; i < view.fieldCount; ++i) {
            const Field& field = view.fields[i];
            if (field.id == 1) {
                CHECK(field.kind == FieldKind::Entity && field.target.ref == expected && field.target.draft == Draft{});
                foundLink = true;
            } else if (field.id == 2) {
                CHECK(field.kind == FieldKind::UInt32 && field.integer == value);
                foundCode = true;
            }
        }
        return foundLink && foundCode;
    };
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageField(store, edit, tag, code(1)));
    OK_OUT(Commit(store, edit, nullptr, 0, required));
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageUnload(store, edit, rows[1].collection));
    OK_OUT(Commit(store, edit, nullptr, 0, required));
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageField(store, edit, tag, code(2)));
    OK_OUT(Commit(store, edit, nullptr, 0, required));
    CHECK(checkTag(expired, 2));

    // Recycling the slot must never silently redirect an old weak link.
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageEntity(store, edit, {}, draft));
    OK_OUT(StageField(store, edit, tag, code(3)));
    Published recycled{};
    OK_OUT(Commit(store, edit, &recycled, 1, required));
    CHECK(recycled.entity.slot == expired.slot && recycled.entity.generation != expired.generation);
    CHECK(checkTag(expired, 3));
    EntityView view{};
    EXPECT_OUT(ReadEntity(store, expired, view), Status::Stale, Reason::StaleEntity);
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageField(store, edit, tag, code(4)));
    OK_OUT(StageField(store, edit, tag, {1, FieldKind::Entity, 0, {}, {expired}}));
    Outcome stale = Commit(store, edit, nullptr, 0, required);
    CHECK(stale.status == Status::Stale && stale.reason == Reason::StaleEntity && stale.index == 1 && stale.field == 1);
    OK_OUT(Discard(store, edit));
    CHECK(checkTag(expired, 3));

    // Repeated deltas must see previous candidates. A late lease failure must
    // roll back both components and preserve the published revision.
    WorldInfo before{}, after{};
    OK_OUT(QueryWorld(store, world, before));
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageField(store, edit, tag, code(4)));
    host.resources.failCheckAfter = 0;
    Outcome untouched = Commit(store, edit, nullptr, 0, required);
    CHECK(untouched.status == Status::Stale && untouched.reason == Reason::Resource &&
          untouched.index == UINT32_MAX && untouched.origin == sprite);
    OK_OUT(Discard(store, edit));
    CHECK(checkTag(expired, 3));
    for (uint32_t attempt = 0; attempt < 2; ++attempt) {
        OK_OUT(Begin(store, world, edit));
        OK_OUT(StageField(store, edit, tag, code(5)));
        OK_OUT(StageField(store, edit, sprite, {1, FieldKind::Texture, 0, kTexBlue}));
        OK_OUT(StageField(store, edit, tag, {1, FieldKind::Entity, 0, {}, {recycled.entity}}));
        OK_OUT(StageTransform(store, edit, {source}, {1, 0, 17, 0, 1, 0}));
        host.resources.failCheckAfter = attempt ? UINT32_MAX : 0;
        Outcome result = Commit(store, edit, nullptr, 0, required);
        if (!attempt) {
            CHECK(result.status == Status::Stale && result.reason == Reason::Resource && result.index == 1);
            OK_OUT(Discard(store, edit));
            CHECK(checkTag(expired, 3));
        } else {
            OK_OUT(result);
            CHECK(checkTag(recycled.entity, 5));
        }
        OK_OUT(QueryWorld(store, world, after));
        CHECK(after.revision == before.revision + attempt);
        OK_OUT(ReadEntity(store, source, view));
        CHECK(view.world.m02 == (attempt ? 17.0f : 0.0f));
        ComponentView image{};
        OK_OUT(ReadComponent(store, sprite, image));
        CHECK(image.bindingCount == 1 && image.bindings[0].binding.key == (attempt ? kTexBlue : kTexRed));
        CHECK(host.resources.liveLeases == 1 && host.provider.liveObjects == 2);
    }

    // Check both uniqueness rules against existing and provisional entries,
    // plus anonymous multiple instances and a slot freed mid-transaction.
    const ComponentRef existing[] = {tag, sprite};
    for (const ComponentRef duplicate : existing) {
        OK_OUT(Begin(store, world, edit));
        OK_OUT(StageComponent(store, edit, {{source}, duplicate.type, 1}, draft));
        Outcome conflict = Commit(store, edit, rows, 6, required);
        CHECK(conflict.status == Status::Conflict && conflict.reason == Reason::Duplicate &&
              conflict.origin == duplicate);
        OK_OUT(Discard(store, edit));
    }
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageComponent(store, edit, {{source}, kTagType, 0}, draft));
    OK_OUT(StageComponent(store, edit, {{source}, kTagType, 0}, draft));
    OK_OUT(StageRemove(store, edit, tag));
    OK_OUT(StageComponent(store, edit, {{source}, kTagType, 1}, draft));
    OK_OUT(Commit(store, edit, rows, 6, required));
    CHECK(required == 3 && rows[2].component.slot == tag.slot && rows[2].component.generation != tag.generation);
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageComponent(store, edit, {{source}, kTagType, 7}, draft));
    OK_OUT(StageComponent(store, edit, {{source}, kTagType, 7}, draft));
    Outcome conflict = Commit(store, edit, rows, 6, required);
    CHECK(conflict.status == Status::Conflict && conflict.reason == Reason::Duplicate && conflict.index == 1);
    CHECK(conflict.origin.entity == source && !conflict.origin.generation);
    OK_OUT(Discard(store, edit));
    OK_OUT(CloseWorld(store, world));
    CHECK(!host.provider.liveObjects && !host.resources.liveLeases);

    // Mirror the scaling probe without imposing a machine-specific time limit.
    // Every entity uses the same local id, then updates arrive in reverse order.
    constexpr uint32_t count = 1024;
    static Published batch[1 + 2 * count]{};
    OK_OUT(OpenWorld(store, world));
    OK_OUT(Begin(store, world, edit));
    OK_OUT(StageCollection(store, edit, 123, a));
    for (uint32_t i = 0; i < count; ++i) {
        OK_OUT(StageEntity(store, edit, {{{}, a}}, owner));
        const Field initial = code(i);
        OK_OUT(StageComponent(store, edit, {{{}, owner}, kTagType, 1, &initial, 1}, draft));
    }
    EXPECT_OUT(Commit(store, edit, batch, 2 * count, required), Status::Capacity, Reason::Capacity);
    CHECK(required == 1 + 2 * count && !host.provider.liveObjects);
    OK_OUT(Commit(store, edit, batch, 1 + 2 * count, required));
    OK_OUT(Begin(store, world, edit));
    for (uint32_t i = count; i > 0; --i) {
        OK_OUT(StageField(store, edit, batch[2 * i].component, code(i + count)));
    }
    OK_OUT(Commit(store, edit, nullptr, 0, required));
    for (uint32_t i = 1; i <= count; ++i) {
        ComponentView item{};
        OK_OUT(ReadComponent(store, batch[2 * i].component, item));
        CHECK(item.ref.entity == batch[2 * i - 1].entity && item.localId == 1);
        CHECK(item.fieldCount && item.fields[0].id == 2 && item.fields[0].integer == i + count);
    }
    CHECK(host.provider.liveObjects == count);
    OK_OUT(CloseWorld(store, world));
    CHECK(host.provider.totalPrepared == host.provider.totalRetired && !host.resources.liveLeases);
    CHECK(host.StopHost());
    return true;
}
