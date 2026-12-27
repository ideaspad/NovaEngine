#include "../app.hpp"

#include <stddef.h>

namespace sample_app {
namespace {

template <size_t N> bool Append(t::Properties& out, const t::Property (&rows)[N]) noexcept {
    if (N > t::kMaxProperties - out.count) {
        return false;
    }
    for (const auto& row : rows) {
        out.rows[out.count++] = row;
    }
    return true;
}

// Both sets use the same fields. Only the name and the source snapshot differ.
// String literals remain valid after this callback, through reply formatting.
bool AddAssignment(t::Properties& out, const Assignment& source, bool historical) noexcept {
    const auto& field = source.field;
    const auto& component = field.component;
    const auto& entity = component.entity;
    const auto& world = entity.world;
    const auto& texture = field.before.key;
    const t::Property rows[]{
        {historical ? "hStore" : "store", world.store},
        {historical ? "hWorld" : "world", world.slot},
        {historical ? "hWorldGen" : "worldGen", world.generation},
        {historical ? "hCollection" : "collection", field.collection.slot},
        {historical ? "hCollectionGen" : "collectionGen", field.collection.generation},
        {historical ? "hEntity" : "entity", entity.slot},
        {historical ? "hEntityGen" : "entityGen", entity.generation},
        {historical ? "hType" : "type", component.type},
        {historical ? "hComponent" : "component", component.slot},
        {historical ? "hComponentGen" : "componentGen", component.generation},
        {historical ? "hRevision" : "revision", field.revision},
        {historical ? "hLocalId" : "localId", field.localId},
        {historical ? "hField" : "field", field.field},
        {historical ? "hRoot" : "root", field.root},
        {historical ? "hAsset" : "asset", field.asset},
        {historical ? "hNode" : "node", field.node},
        {historical ? "hSiteCount" : "siteCount", field.siteCount},
        {historical ? "hSite" : "site", field.siteCount ? field.sites[0] : 0},
        {historical ? "hLease" : "lease", field.before.lease},
        {historical ? "hGuid" : "guid", texture.guid},
        {historical ? "hSlice" : "slice", texture.localId},
        {historical ? "hVariant" : "variant", texture.variant},
        {historical ? "hWrite" : "write", source.write},
        {historical ? "hLayer" : "layer", source.layer},
        {historical ? "hMainState" : "mainState", source.states[0]},
        {historical ? "hPreviewState" : "previewState", source.states[1]},
        {historical ? "hSiblingState" : "siblingState", source.states[2]},
    };
    return Append(out, rows);
}

bool AddCurrent(t::Properties& out, const App& app) noexcept {
    const auto& update = app.update;
    const auto& scenes = app.scenes;
    const bool current = update.observedMount && update.observedMount == app.current.version.mount;
    const bool native = app.current.target == r::Target::Windows;
    const Use empty{};
    const auto& texture = current ? update.firstTexture : empty;
    const auto& main = current ? update.firstMain : empty;
    const auto& preview = current ? update.firstPreview : empty;
    const t::Property rows[]{
        {"nested", scenes.nested},
        {"visible", update.visible},
        {"device", update.gate.device},
        {"generation", update.gate.generation},
        {"owner", update.gate.session},
        {"accepted", update.accepted},
        {"prepared", update.prepared},
        {"published", update.published},
        {"failedStage", update.failedStage},
        {"failedGuid", update.failedGuid},
        {"acceptedSession", update.acceptedSession},
        {"acceptedSeq", update.acceptedSeq},
        {"firstTexture", texture.frame},
        {"firstTextureSubmission", texture.submission},
        {"firstTexturePresented", native ? texture.presented : 0},
        {"firstMain", main.frame},
        {"firstMainSubmission", main.submission},
        {"firstMainPresented", native ? main.presented : 0},
        {"firstPreview", preview.frame},
        {"firstPreviewSubmission", preview.submission},
        {"firstPreviewPresented", native ? preview.presented : 0},
        {"mainLease", scenes.leases[0]},
        {"siblingLease", scenes.siblingLease},
        {"mainWorld", scenes.worlds[0].slot},
        {"mainWorldGen", scenes.worlds[0].generation},
        {"mainEntity", scenes.sprites[0].entity.slot},
        {"mainEntityGen", scenes.sprites[0].entity.generation},
        {"mainComponent", scenes.sprites[0].slot},
        {"mainComponentGen", scenes.sprites[0].generation},
        {"mainCollection", scenes.collections[0].slot},
        {"mainCollectionGen", scenes.collections[0].generation},
    };
    return Append(out, rows) && AddAssignment(out, update.live, false);
}

} // namespace

Status ObserveUpdate(void* context, const t::Reply& reply, t::Properties& out) noexcept {
    if (!context) {
        return Status::Invalid;
    }
    const auto& app = *static_cast<const App*>(context);
    t::Properties properties{};
    if (!AddCurrent(properties, app)) {
        return Status::Capacity;
    }

    // Only a successful lookup carries the original view. A step receipt or
    // an evicted entry must never borrow the current assignment as evidence.
    const auto& key = reply.view.frame.key;
    if (key.submission) {
        for (const auto& entry : app.update.history) {
            if (entry.key != key) {
                continue;
            }
            const t::Property ticket[]{
                {"hFrame", key.frame.frameId},        {"hSubmission", key.submission}, {"hTarget", key.target},
                {"hTargetGen", key.targetGeneration}, {"hDevice", key.token.device},   {"hEpoch", key.token.epoch},
                {"hValue", key.token.value},
            };
            if (!Append(properties, ticket) || !AddAssignment(properties, entry.source, true)) {
                return Status::Capacity;
            }
            break;
        }
    }
    out = properties;
    return Status::Ok;
}

} // namespace sample_app
