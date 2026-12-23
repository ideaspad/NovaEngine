#pragma once

#include "runtime_app_internal.hpp"
#include "live_visual_slot.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)

namespace nova::runtime2d::internal {

// Exactly one script-controlled image per dedicated document. Keep the
// document table authoritative for session, world and binding generation.
[[nodiscard]] inline uint64_t ImageWindowLease(const ui_presentation::DocumentTableIdentity& id) noexcept {
    return (static_cast<uint64_t>(id.documentGeneration) << 32u) | id.documentSlot;
}

[[nodiscard]] inline bool IsImageWindowLive(const ui::UiWindowStack& stack,
                                           const LiveUiSlotBindingRecord& image) noexcept {
    return stack.GetWindowState(image.window) == ui::UiWindowState::Active;
}

[[nodiscard]] inline Result<presentation::UiScriptImageLease> MountUiImage(
    Runtime2DAppImpl& app, LivePresentationBundle& b, uint32_t doc, StringView windowId,
    uint64_t slotKey, const presentation::UiSlotMountDesc& slot) noexcept {
    if (doc == 0u || doc > b.uiMountedDocs.Size() || slotKey == 0u || windowId.IsEmpty() ||
        slot.viewKey.IsEmpty() || slot.viewKey.Size() >= 64u || slot.viewKey.ContainsEmbeddedNul() ||
        !slot.viewKey.CheckUtf8().IsValid() || !slot.ownedByDocument || slot.sourceInstanceId == 0u ||
        slot.spineActor || slot.targetSlot != 0u) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid script image slot");
    }
    ui::UiWindowInfo win{};
    if (!b.novaViewRegistered || app.uiWindowStack.GetWindowInfo(windowId, win).IsErr() ||
        !app.uiWindowStack.HasUniqueWindowView(windowId, slot.viewKey)) {
        return MakeRuntimeError(ErrorCode::NotFound, "expected a unique nova-view in an active window");
    }
    const uint64_t world = app.activeWorldKey != 0u ? app.activeWorldKey : 1u;
    if (b.uiMountedDocActive[doc - 1u] || b.uiBridge.IsSourceAlive(world, slot.sourceInstanceId)) {
        return MakeRuntimeError(ErrorCode::AlreadyExists, "document or image source already mounted");
    }
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        if (b.uiMountedDocActive[i] && b.uiMountedDocWindowIds[i].Equals(windowId)) {
            return MakeRuntimeError(ErrorCode::AlreadyExists, "window already has a binding table");
        }
    }
    ui_presentation::SlotBindingDesc desc{};
    desc.viewKey.Assign(slot.viewKey);
    desc.sourceWorldKey = world;
    desc.sourceInstanceId = slot.sourceInstanceId;
    desc.sourceKind = ui_presentation::SlotSourceKind::Sprite;
    desc.ownership = ui_presentation::SlotOwnership::Own;
    desc.sourceExtent = Vec2(slot.sourceWidth, slot.sourceHeight);
    desc.inputMode = slot.interactive ? ui_presentation::SlotInputMode::Box : ui_presentation::SlotInputMode::None;
    desc.elementPointerEventsAuto = slot.interactive;
    if (!slot.worldSpaceSource) desc.clockDomain = ui_presentation::PresentationClockDomain::UIUnscaled;
    ui_presentation::PresentationSourceDesc source{};
    source.worldKey = world;
    source.sourceInstanceId = slot.sourceInstanceId;
    source.kind = desc.sourceKind;
    source.clockDomain = desc.clockDomain;
    source.extent = desc.sourceExtent;
    const auto registered = b.uiBridge.RegisterSource(source);
    if (registered.IsErr()) return registered.GetError();
    const uint64_t rev = app.screenAdapter.MetricsRevision();
    const auto mounted = b.uiBridge.MountDocumentBindingTable(world, 1u, 1u, doc, rev ? rev : 1u,
        Span<const ui_presentation::SlotBindingDesc>(&desc, 1u));
    if (mounted.IsErr()) {
        b.uiBridge.UnregisterSource(world, slot.sourceInstanceId);
        return mounted.GetError();
    }
    const auto& id = mounted.Value();
    b.uiMountedDocs[doc - 1u] = id;
    b.uiMountedDocActive[doc - 1u] = true;
    b.uiMountedDocWindowIds[doc - 1u].Assign(windowId);
    auto& image = b.uiSlotBindings[doc - 1u];
    image = {};
    image.slotKey = slotKey;
    image.window = win.handle;
    image.width = slot.sourceWidth;
    image.height = slot.sourceHeight;
    image.sourceInstanceId = slot.sourceInstanceId;
    return Result<presentation::UiScriptImageLease>::Success({ImageWindowLease(id), slotKey, id.bindingGeneration});
}

[[nodiscard]] inline Result<void> WriteUiImage(LivePresentationBundle& b, uint64_t worldKey,
                                               const LiveUiSlotBindingRecord& image,
                                               rhi::TextureHandle texture) noexcept {
    ui_presentation::ColorPatchPrimitive p{};
    p.localRect = {0.0f, 0.0f, image.width, image.height};
    p.color = {1.0f, 1.0f, 1.0f, 1.0f};
    p.stableSourceId = image.sourceInstanceId;
    p.texture = texture;
    return b.uiBridge.UpdateSourcePrimitives(worldKey, image.sourceInstanceId,
        Span<const ui_presentation::ColorPatchPrimitive>(&p, texture.IsValid() ? 1u : 0u));
}

// Update before PrepareFrame. Texture handles can change after device loss,
// and an unloaded texture or closed window must never paint a fallback quad.
inline void RefreshUiImages(LivePresentationBundle& b, const ui::UiWindowStack& stack,
                            const Renderer2D& renderer) noexcept {
    PruneUiPreviews(b, stack);
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        auto& image = b.uiSlotBindings[i];
        image.prepared = {};
        if (image.slotKey == 0u || image.textureGuid == 0u || !b.uiMountedDocActive[i]) continue;
        const auto texture = IsImageWindowLive(stack, image)
            ? renderer.ResolveProjectTexture(image.textureGuid) : rhi::TextureHandle{};
        const auto& id = b.uiMountedDocs[i];
        if (WriteUiImage(b, id.worldKey, image, texture).IsOk() && texture.IsValid()) {
            image.prepared = {id.documentGeneration, id.bindingGeneration};
        }
    }
}

// Stamp the published frame with the identity that prepared it. A close,
// remount or content rebind invalidates both stamps, even for the same GPU
// texture and document slot. The query also checks the actual sampled draw.
inline void PublishUiImages(LivePresentationBundle& b, bool success) noexcept {
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        auto& image = b.uiSlotBindings[i];
        image.published = success ? image.prepared : LiveUiSlotBindingRecord::DrawIdentity{};
        image.prepared = {};
    }
}

[[nodiscard]] inline ErrorCode ApplyUiSlotCommand(LivePresentationBundle& b, const ui::UiWindowStack& stack,
                                                   const Renderer2D& renderer, uint64_t worldKey,
                                                   const ScriptPresentationCmd& cmd) noexcept {
    PruneUiPreviews(b, stack);
    if (cmd.flags == 1u && cmd.u32B == 0u) return ApplyDeclaredPreview(b, stack, worldKey, cmd);
    if (cmd.flags != 0u || !cmd.u32B) return ErrorCode::InvalidArgument;
    const uint32_t doc = static_cast<uint32_t>(cmd.keyA);
    if (doc == 0u || doc > b.uiMountedDocs.Size() || !b.uiMountedDocActive[doc - 1u]) return ErrorCode::NotFound;
    auto& image = b.uiSlotBindings[doc - 1u];
    if (image.slotKey == 0u || image.slotKey != cmd.keyB) return ErrorCode::NotFound;
    const auto& id = b.uiMountedDocs[doc - 1u];
    if (ImageWindowLease(id) != cmd.keyA || cmd.u32B != id.bindingGeneration || id.worldKey != worldKey ||
        !id.MatchesBinding(b.uiBridge.ActiveDocumentIdentity(doc)) || !IsImageWindowLive(stack, image)) {
        return ErrorCode::StaleLease;
    }
    if (image.windowKey != 0u) {
        if (cmd.opcode == ScriptUnifiedOpCode::PresUiBindImage) return ErrorCode::IncompatibleContent;
        auto declared = cmd;
        declared.keyA = image.windowKey;
        return ApplyDeclaredPreview(b, stack, worldKey, declared);
    }
    if (cmd.opcode == ScriptUnifiedOpCode::PresUiBindVisual) return ErrorCode::IncompatibleContent;
    uint64_t guid = 0u;
    rhi::TextureHandle texture{};
    if (cmd.opcode == ScriptUnifiedOpCode::PresUiUnbind) {
        if (image.textureGuid == 0u) return ErrorCode::NotFound;
    } else {
        const auto* target = b.FindBatchEntity(cmd.targetLocalRef);
        if (!target) return ErrorCode::InvalidHandle;
        for (size_t i = 0u; i < b.boundSpritePoses.Size(); ++i) {
            if (!(b.boundSpritePoses.Data()[i].target == target->entity)) continue;
            const auto& ref = b.activeSpriteDraws.Data()[i].image;
            if (ref.tag != ::nova::presentation::sprites::SpriteImageTag::Texture ||
                (cmd.assetGuid != 0u && ref.guid != cmd.assetGuid)) continue;
            if (guid != 0u && guid != ref.guid) return ErrorCode::InvalidArgument;
            guid = ref.guid;
        }
        if (guid == 0u) return ErrorCode::MissingDependency;
        texture = renderer.ResolveProjectTexture(guid);
        if (!texture.IsValid()) return ErrorCode::NotFound;
    }
    const auto result = WriteUiImage(b, worldKey, image, texture);
    if (result.IsErr()) return result.Code();
    image.prepared = {};
    image.published = {};
    image.textureGuid = guid;
    return ErrorCode::Ok;
}

} // namespace nova::runtime2d::internal
#endif
