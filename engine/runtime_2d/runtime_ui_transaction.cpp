#include "runtime_app_internal.hpp"

namespace nova::runtime2d {

using namespace internal;

// Prepared window and binding tokens are owned by one transaction until commit or reverse cancellation.
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace {
ui::UiWindowDesc BuildWindowDescFromStagedOp(const StagedUiOp& op) noexcept {
    ui::UiWindowDesc desc{};
    desc.windowId = StringView(op.modelOrWinId);
    desc.mode = static_cast<ui::UiWindowMode>(static_cast<uint8_t>(op.layerMode));
    if (op.inlineRml) {
        desc.rmlContent = StringView(op.fieldOrRml);
    } else {
        desc.rmlPath = StringView(op.fieldOrRml);
    }
    desc.isInlineRml = op.inlineRml;
    if (op.textOrStyle[0] != '\0') {
        desc.stylePathOrContent = StringView(op.textOrStyle);
        desc.applyInitialStyle = true;
        desc.isInlineStyle = op.inlineStyle;
    }
    desc.defaultFocusElementId = StringView(op.focusId);
    desc.backdropElementId = StringView(op.backdropId);
    desc.handleBackAction = op.handleBack;
    desc.closeOnBackdropClick = op.closeOnBackdrop;
    return desc;
}
} // namespace
#endif

void Runtime2DAppImpl::CancelStagedUiTransaction(StagedUiTransaction& tx) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        for (size_t i = tx.entries.Size(); i > 0u; --i) {
            PreparedUiOpEntry& entry = tx.entries.Data()[i - 1u];
            if (entry.hasPreparedTicket) {
                (void)uiWindowStack.CancelPreparingWindow(entry.prepareTicket);
                entry.hasPreparedTicket = false;
                entry.prepareTicket = ui::UiWindowPrepareTicket{};
            }
        }
    }
#endif
    tx.ClearState();
}

Result<void> Runtime2DAppImpl::PrepareStagedScriptUiOps(const ScriptWorldContextAdapter& ctx,
                                                        WorldMetaState& targetMeta,
                                                        StagedUiTransaction& outTx) noexcept {
    CancelStagedUiTransaction(outTx);
    const Span<const StagedUiOp> ops = ctx.StagedUiOps();
    if (ops.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!outTx.entries.GetAllocator().IsValid()) {
        outTx.entries = Array<PreparedUiOpEntry>(allocator);
    }
    if (outTx.entries.Capacity() < ops.Size() && !outTx.entries.Reserve(ops.Size())) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI transaction OOM", 19u));
    }

    auto failPrepare = [&](Error err) noexcept -> Result<void> {
        CancelStagedUiTransaction(outTx);
        return Result<void>::Failure(err);
    };

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    struct VirtualWinEntry {
        char id[64]{};
        uint32_t preparedEntryIdx = UINT32_MAX;
    };
    FixedArray<VirtualWinEntry, ui::UiWindowStack::kMaxWindowStackDepth> vstack{};
    uint32_t vcount = 0u;
    bool reservedHud = false;
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        const uint32_t depth = uiWindowStack.GetStackDepth();
        // The inline host commits its HUD after typed bindings in on_reset.
        // Reserve its base slot now so PopTo, duplicate and capacity checks
        // describe the final stack even before the first visible frame.
        if (inlineHudPending && depth == 0u) {
            reservedHud = true;
            CopyUtf8(vstack[0].id, sizeof(vstack[0].id), StringView("hud"));
            ++vcount;
        }
        for (uint32_t i = 0u; i < depth && vcount < ui::UiWindowStack::kMaxWindowStackDepth; ++i) {
            CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), uiWindowStack.GetWindowIdAt(i));
            vstack[vcount].preparedEntryIdx = UINT32_MAX;
            ++vcount;
        }
    }

    auto findVirtualWin = [&](StringView id) noexcept -> int32_t {
        for (uint32_t i = 0u; i < vcount; ++i) {
            if (StringView(vstack[i].id) == id) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    };

    struct VirtualFieldEntry {
        char model[64]{};
        char field[64]{};
        StagedUiOpKind kind = StagedUiOpKind::BindInt32;
    };
    Array<VirtualFieldEntry> vfields(allocator);
    if (!vfields.Reserve(ops.Size())) {
        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI field validation OOM", 18u));
    }
#endif

    for (size_t i = 0u; i < ops.Size(); ++i) {
        const StagedUiOp& op = ops[i];
        if (op.kind == StagedUiOpKind::LocaleSwitch) {
            if (loc) {
                const StringView tag(op.modelOrWinId);
                if (tag.IsEmpty() || tag.Size() >= 32u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid locale tag", 20u));
                }
                if (!registeredLocales.IsEmpty()) {
                    bool found = false;
                    for (size_t li = 0u; li < registeredLocales.Size(); ++li) {
                        if (StringView(registeredLocales.Data()[li].localeTag) == tag) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "unregistered locale tag", 20u));
                    }
                }
                PreparedUiOpEntry entry{};
                entry.op = op;
                if (!outTx.entries.TryPushBack(entry)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 20u));
                }
                CopyUtf8(targetMeta.activeLocale, sizeof(targetMeta.activeLocale), tag);
            }
            continue;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiWindowStack.IsInitialized()) {
            if (headless) continue;
            return failPrepare(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "no runtime UI window stack", 19u));
        }
        switch (op.kind) {
            case StagedUiOpKind::BindInt32:
            case StagedUiOpKind::BindFloat32:
            case StagedUiOpKind::BindBool:
            case StagedUiOpKind::BindText: {
                const StringView modelName(op.modelOrWinId);
                const StringView fieldName(op.fieldOrRml);
                if (modelName.IsEmpty() || modelName.Size() >= 64u || fieldName.IsEmpty() || fieldName.Size() >= 64u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI model or field name", 18u));
                }
                if (op.kind == StagedUiOpKind::BindFloat32 && !isfinite(op.f32Val)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite UI float bind", 18u));
                }
                if (op.kind == StagedUiOpKind::BindText && !StringView(op.textOrStyle).CheckUtf8().IsValid()) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidEncoding, "invalid UI text UTF-8", 18u));
                }
                for (size_t fi = 0u; fi < vfields.Size(); ++fi) {
                    const VirtualFieldEntry& vf = vfields.Data()[fi];
                    if (StringView(vf.model) == modelName && StringView(vf.field) == fieldName) {
                        if (vf.kind != op.kind) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "staged UI field type mismatch", 18u));
                        }
                        break;
                    }
                }
                Result<void> typeCheck = Result<void>::Success();
                if (op.kind == StagedUiOpKind::BindInt32) {
                    int32_t tmp = 0;
                    typeCheck = uiWindowStack.GetModelInt32(modelName, fieldName, tmp);
                } else if (op.kind == StagedUiOpKind::BindFloat32) {
                    float tmp = 0.0f;
                    typeCheck = uiWindowStack.GetModelFloat32(modelName, fieldName, tmp);
                } else if (op.kind == StagedUiOpKind::BindBool) {
                    bool tmp = false;
                    typeCheck = uiWindowStack.GetModelBool(modelName, fieldName, tmp);
                } else {
                    ui::UiFixedText<256> tmp{};
                    typeCheck = uiWindowStack.GetModelText(modelName, fieldName, tmp);
                }
                if (typeCheck.IsErr() && typeCheck.Code() != ErrorCode::NotFound) {
                    return failPrepare(typeCheck.GetError());
                }
                VirtualFieldEntry vf{};
                CopyUtf8(vf.model, sizeof(vf.model), modelName);
                CopyUtf8(vf.field, sizeof(vf.field), fieldName);
                vf.kind = op.kind;
                (void)vfields.TryPushBack(vf);
                PreparedUiOpEntry entry{};
                entry.op = op;
                if (!outTx.entries.TryPushBack(entry)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                }
                break;
            }
            case StagedUiOpKind::PushWindow: {
                const StringView winId(op.modelOrWinId);
                if (winId.IsEmpty() || winId.Size() >= 64u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid windowId", 19u));
                }
                if (findVirtualWin(winId) >= 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate windowId in step transaction", 19u));
                }
                if (vcount >= ui::UiWindowStack::kMaxWindowStackDepth) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity, "window stack full", 19u));
                }
                const ui::UiWindowDesc desc = BuildWindowDescFromStagedOp(op);
                PreparedUiOpEntry entry{};
                entry.op = op;
                const uint32_t entryIdx = static_cast<uint32_t>(outTx.entries.Size());
                const bool sameStepReopen = uiWindowStack.IsWindowAlive(winId);
                Result<ui::UiWindowPrepareTicket> pr =
                    uiWindowStack.BeginPushWindow(desc, true, /*allowActiveSameId=*/sameStepReopen);
                if (pr.IsOk()) {
                    entry.hasPreparedTicket = true;
                    entry.prepareTicket = pr.Value();
                } else if (sameStepReopen && pr.Code() == ErrorCode::OutOfCapacity) {
                    // All 32 physical slots are live until the earlier same-step close runs at commit;
                    // still validate the candidate RML/CSS/document payload so invalid payloads fail in prepare.
                    Result<void> vr = uiWindowStack.ValidateWindowCandidate(desc);
                    if (vr.IsErr()) {
                        return failPrepare(vr.GetError());
                    }
                } else {
                    return failPrepare(pr.GetError());
                }
                if (!outTx.entries.TryPushBack(entry)) {
                    if (entry.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(entry.prepareTicket);
                    }
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                }
                CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), winId);
                vstack[vcount].preparedEntryIdx = entryIdx;
                ++vcount;
                break;
            }
            case StagedUiOpKind::PopWindow: {
                if (vcount == 0u || (reservedHud && vcount == 1u)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "window stack is empty", 19u));
                }
                --vcount;
                if (vstack[vcount].preparedEntryIdx != UINT32_MAX) {
                    PreparedUiOpEntry& pe = outTx.entries.Data()[vstack[vcount].preparedEntryIdx];
                    if (pe.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                        pe.hasPreparedTicket = false;
                        pe.prepareTicket = ui::UiWindowPrepareTicket{};
                    }
                    pe.skipOnCommit = true;
                } else {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::CloseWindow: {
                const StringView winId(op.modelOrWinId);
                const int32_t idx = findVirtualWin(winId);
                if (idx < 0 || (reservedHud && idx == 0)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "windowId not found", 19u));
                }
                const uint32_t uIdx = static_cast<uint32_t>(idx);
                const uint32_t prepIdx = vstack[uIdx].preparedEntryIdx;
                for (uint32_t k = uIdx; k + 1u < vcount; ++k) {
                    vstack[k] = vstack[k + 1u];
                }
                --vcount;
                if (prepIdx != UINT32_MAX) {
                    PreparedUiOpEntry& pe = outTx.entries.Data()[prepIdx];
                    if (pe.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                        pe.hasPreparedTicket = false;
                        pe.prepareTicket = ui::UiWindowPrepareTicket{};
                    }
                    pe.skipOnCommit = true;
                } else {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::PopToWindow: {
                const StringView winId(op.modelOrWinId);
                const int32_t idx = findVirtualWin(winId);
                if (idx < 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "PopTo target windowId not found", 19u));
                }
                const uint32_t targetU = static_cast<uint32_t>(idx);
                bool hasLiveToPop = false;
                for (uint32_t k = vcount; k > targetU + 1u; --k) {
                    const uint32_t popIdx = k - 1u;
                    if (vstack[popIdx].preparedEntryIdx != UINT32_MAX) {
                        PreparedUiOpEntry& pe = outTx.entries.Data()[vstack[popIdx].preparedEntryIdx];
                        if (pe.hasPreparedTicket) {
                            (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                            pe.hasPreparedTicket = false;
                            pe.prepareTicket = ui::UiWindowPrepareTicket{};
                        }
                        pe.skipOnCommit = true;
                    } else {
                        hasLiveToPop = true;
                    }
                }
                vcount = targetU + 1u;
                if (hasLiveToPop) {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::LocaleSwitch:
                break;
        }
#else
        // The logic-only headless profile consumes facts without a presentation host.
        if (!headless) {
            return failPrepare(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "runtime UI is not built", 19u));
        }
#endif
    }

    outTx.active = !outTx.entries.IsEmpty();
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::CommitStagedUiTransaction(StagedUiTransaction& tx,
                                                         WorldMetaState& targetMeta) noexcept {
    if (!tx.active) {
        tx.ClearState();
        return Result<void>::Success();
    }
    Result<void> result = Result<void>::Success();
    for (size_t i = 0u; i < tx.entries.Size() && result.IsOk(); ++i) {
        PreparedUiOpEntry& entry = tx.entries.Data()[i];
        if (entry.skipOnCommit) {
            continue;
        }
        const StagedUiOp& op = entry.op;
        if (op.kind == StagedUiOpKind::LocaleSwitch) {
            if (loc) {
                result = SwitchLocaleTransactional(StringView(op.modelOrWinId));
                if (result.IsOk()) {
                    CopyUtf8(targetMeta.activeLocale, sizeof(targetMeta.activeLocale), StringView(op.modelOrWinId));
                    stepLocaleChanged = true;
                }
            }
            continue;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiWindowStack.IsInitialized()) {
            result = MakeRuntimeError(ErrorCode::InvalidState, "UI closed after window preparation", 19u);
            break;
        }
        switch (op.kind) {
            case StagedUiOpKind::BindInt32:
                result = uiWindowStack.SetModelInt32(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.i32Val);
                break;
            case StagedUiOpKind::BindFloat32:
                result = uiWindowStack.SetModelFloat32(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.f32Val);
                break;
            case StagedUiOpKind::BindBool:
                result = uiWindowStack.SetModelBool(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.boolVal);
                break;
            case StagedUiOpKind::BindText:
                result = uiWindowStack.SetModelText(StringView(op.modelOrWinId), StringView(op.fieldOrRml),
                                                    StringView(op.textOrStyle));
                break;
            case StagedUiOpKind::PushWindow: {
                if (entry.hasPreparedTicket) {
                    const ui::UiWindowPrepareTicket ticket = entry.prepareTicket;
                    entry.hasPreparedTicket = false;
                    entry.prepareTicket = ui::UiWindowPrepareTicket{};
                    Result<ui::UiWindowHandle> cr = uiWindowStack.CompletePushWindow(ticket, nullptr);
                    if (cr.IsErr()) {
                        result = cr.GetError();
                    }
                } else {
                    const ui::UiWindowDesc desc = BuildWindowDescFromStagedOp(op);
                    Result<ui::UiWindowHandle> pr = uiWindowStack.PushWindow(desc);
                    if (pr.IsErr()) {
                        result = pr.GetError();
                    }
                }
                break;
            }
            case StagedUiOpKind::PopWindow:
                result = uiWindowStack.PopWindow();
                if (result.IsOk()) {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            case StagedUiOpKind::CloseWindow:
                result = uiWindowStack.CloseWindow(StringView(op.modelOrWinId));
                if (result.IsOk()) {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            case StagedUiOpKind::PopToWindow: {
                const auto popped = uiWindowStack.PopTo(StringView(op.modelOrWinId));
                if (popped.IsErr()) {
                    result = popped.GetError();
                } else {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            }
            case StagedUiOpKind::LocaleSwitch:
                break;
        }
#endif
    }
    if (result.IsErr()) {
        CancelStagedUiTransaction(tx);
        return result;
    }
    tx.ClearState();
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::ApplyStagedScriptUiOps(const ScriptWorldContextAdapter& ctx,
                                                      WorldMetaState& targetMeta) noexcept {
    StagedUiTransaction localTx(allocator);
    Result<void> prep = PrepareStagedScriptUiOps(ctx, targetMeta, localTx);
    if (prep.IsErr()) {
        return prep;
    }
    return CommitStagedUiTransaction(localTx, targetMeta);
}

} // namespace nova::runtime2d
