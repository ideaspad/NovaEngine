#pragma once

#include "runtime_app_internal.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace nova::runtime2d::internal {

[[nodiscard]] inline ErrorCode ReleaseUiPreview(LivePresentationBundle& b, size_t index) noexcept {
    const auto result = b.uiBridge.CloseDocument(b.uiMountedDocs[index], 0u);
    if (!result) return result.Code();
    b.uiMountedDocActive[index] = false;
    b.uiMountedDocWindowIds[index].Clear();
    b.uiMountedDocs[index] = {};
    b.uiSlotBindings[index] = {};
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        if (b.uiMountedDocActive[i]) return ErrorCode::Ok;
    }
    b.uiSlotDrawsLastFrame = 0u;
    return ErrorCode::Ok;
}

// A stack handle, not the reusable window name, owns the borrowed preview.
// Prune before both extraction and command dispatch, including a close and
// reopen in one step. Never close an independently mounted manual document.
inline void PruneUiPreviews(LivePresentationBundle& b, const ui::UiWindowStack& stack) noexcept {
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        const auto& record = b.uiSlotBindings[i];
        if (!record.windowKey || !b.uiMountedDocActive[i]) continue;
        bool alive = stack.GetWindowState(record.window) == ui::UiWindowState::Active;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
        alive = alive && b.spinePreview.HasActor(b.uiMountedDocs[i].worldKey, record.sourceInstanceId);
#endif
        if (!alive) (void)ReleaseUiPreview(b, i);
    }
}

[[nodiscard]] inline ErrorCode ApplyDeclaredPreview(LivePresentationBundle& b, const ui::UiWindowStack& stack,
                                                    uint64_t worldKey, const ScriptPresentationCmd& cmd) noexcept {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    if (!b.spineActors || !b.activeProfileConfig.enableSpine) return ErrorCode::UnsupportedPlatform;
    if (!b.novaViewRegistered) return ErrorCode::MissingDependency;
    const auto declared = stack.ResolveDeclaredView(cmd.keyA, cmd.keyB);
    if (!declared) return declared.Code();
    const auto& view = declared.Value();
    size_t freeIndex = b.uiMountedDocs.Size();
    size_t existing = b.uiMountedDocs.Size();
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        if (!b.uiMountedDocActive[i]) {
            if (freeIndex == b.uiMountedDocs.Size()) freeIndex = i;
            continue;
        }
        const auto& binding = b.uiSlotBindings[i];
        if (binding.windowKey != cmd.keyA && !b.uiMountedDocWindowIds[i].Equals(view.windowId.View())) continue;
        if (existing != b.uiMountedDocs.Size() || binding.windowKey != cmd.keyA || binding.slotKey != cmd.keyB) {
            return ErrorCode::DuplicateKey;
        }
        const auto& id = b.uiMountedDocs[i];
        if (!(binding.window == view.window) || id.worldKey != worldKey ||
            !id.MatchesBinding(b.uiBridge.ActiveDocumentIdentity(id.documentSlot))) return ErrorCode::StaleLease;
        existing = i;
    }
    const bool rebind = existing != b.uiMountedDocs.Size();
    if (cmd.opcode == ScriptUnifiedOpCode::PresUiUnbind) {
        return rebind ? ReleaseUiPreview(b, existing) : ErrorCode::NotFound;
    }
    if (cmd.opcode != ScriptUnifiedOpCode::PresUiBindVisual) return ErrorCode::InvalidArgument;
    const auto* target = b.FindBatchEntity(cmd.targetLocalRef);
    if (!target || !b.spinePreview.HasActor(worldKey, target->entity.local.raw)) return ErrorCode::InvalidHandle;
    const size_t index = rebind ? existing : freeIndex;
    if (index == b.uiMountedDocs.Size()) return ErrorCode::OutOfCapacity;

    ui_presentation::SlotBindingDesc desc{};
    desc.viewKey = view.viewKey;
    desc.inputMode = ui_presentation::SlotInputMode::None;
    desc.elementPointerEventsAuto = false;
    desc.ownership = ui_presentation::SlotOwnership::Borrow;
    desc.sourceKind = ui_presentation::SlotSourceKind::SpineActor;
    desc.sourceInstanceId = target->entity.local.raw;
    desc.sourceWorldKey = worldKey;
    desc.sourceExtent = Vec2(128.0f, 128.0f);
    const auto mounted = rebind
        ? b.uiBridge.RebindDocumentSlot(b.uiMountedDocs[index], 0u, desc)
        : b.uiBridge.MountDocumentBindingTable(worldKey, 1u, 1u, static_cast<uint32_t>(index + 1u),
              view.layoutRevision, Span<const ui_presentation::SlotBindingDesc>(&desc, 1u));
    if (!mounted) return mounted.Code();
    b.uiMountedDocs[index] = mounted.Value();
    b.uiMountedDocActive[index] = true;
    b.uiMountedDocWindowIds[index] = view.windowId;
    auto& binding = b.uiSlotBindings[index];
    binding = {};
    binding.window = view.window;
    binding.windowKey = cmd.keyA;
    binding.slotKey = cmd.keyB;
    binding.sourceInstanceId = desc.sourceInstanceId;
    return ErrorCode::Ok;
#else
    (void)b;
    (void)stack;
    (void)worldKey;
    (void)cmd;
    return ErrorCode::UnsupportedPlatform;
#endif
}

} // namespace nova::runtime2d::internal
#endif
