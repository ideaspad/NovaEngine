#define NOVA_UI_INTERNAL_BRIDGE 1
#include "rmlui_bridge_private.h"

#include <stdio.h>

namespace nova::ui {

namespace detail {

bool ValidFieldText(StringView text) noexcept {
    return text.Size() <= kMaxModelFieldTextBytes && ValidateUtf8(text.Data(), text.Size()).IsValid() &&
           (text.IsEmpty() || memchr(text.Data(), 0, text.Size()) == nullptr);
}

void QueueField(ContextSlot& ctx, ModelFieldSlot& field) noexcept {
    if (!field.pending) {
        field.nextPending = ctx.pendingFields;
        ctx.pendingFields = &field;
        field.pending = true;
    }
}

void FinishFields(ContextSlot& ctx, bool publish) noexcept {
    while (ctx.pendingFields != nullptr) {
        ModelFieldSlot& f = *ctx.pendingFields;
        ctx.pendingFields = f.nextPending;
        f.pending = false;
        if (!publish) {
            continue;
        }
        switch (f.kind) {
        case ModelFieldKind::Int32:
            if (f.intValue == f.pendingInt) {
                continue;
            }
            f.intValue = f.pendingInt;
            break;
        case ModelFieldKind::Bool:
            if (f.boolValue == f.pendingBool) {
                continue;
            }
            f.boolValue = f.pendingBool;
            break;
        case ModelFieldKind::Float32:
            if (f.floatValue == f.pendingFloat) {
                continue;
            }
            f.floatValue = f.pendingFloat;
            break;
        case ModelFieldKind::Text:
            if (f.textValue.View() == f.pendingText.View()) {
                continue;
            }
            // O(1) swap avoids allocation inside the commit/flush path and reuses both String capacities.
            std::swap(f.textValue, f.pendingText);
            break;
        }
        f.owner->handle.DirtyVariable(Rml::String(f.name.CStr(), f.name.length));
        ++ctx.stats.dirtyNotifications;
        ctx.dirty = true;
    }
}

void Unsubscribe(ContextSlot& ctx) noexcept {
    if (ctx.subscription.IsValid()) {
        FinishFields(ctx, false);
        ctx.subscription = {};
        ctx.sources.Fill(nullptr);
        ctx.actionQueueCount = 0;
        ctx.stepDedupCount = 0;
    }
}

} // namespace detail

namespace {

using namespace detail;

struct BindingDefault {
    int32_t integer = 0;
    float real = 0.0f;
    bool boolean = false;
    StringView text{};
};

[[nodiscard]] bool ReadDefault(const UiBinding& binding, const UiProperty& prop, BindingDefault& out) noexcept {
    const auto repr = prop.defaultRepr;
    if (!(prop.flags & (1u << 3)) || prop.typeName != binding.typeName ||
        prop.exactTypeGuid != binding.exactTypeGuid || !ValidFieldText(repr)) {
        return false;
    }
    UiFixedText<128> buffer{};
    char* end = nullptr;
    switch (binding.target) {
    case UiFieldType::Int32: {
        if (repr.Size() >= 128u) {
            return false;
        }
        buffer.Assign(repr);
        if (prop.typeName != "Int32" && !(prop.typeName == "Int64" && prop.exactTypeGuid)) {
            return false;
        }
        const auto n = strtoll(buffer.CStr(), &end, 10);
        if (repr.IsEmpty() || *end || n < INT32_MIN || n > INT32_MAX) {
            return false;
        }
        out.integer = static_cast<int32_t>(n);
        return true;
    }
    case UiFieldType::Float32:
        if (repr.Size() >= 128u) {
            return false;
        }
        buffer.Assign(repr);
        if (prop.typeName != "Float32" && !(prop.typeName == "Float64" && prop.exactTypeGuid)) {
            return false;
        }
        out.real = strtof(buffer.CStr(), &end);
        return !repr.IsEmpty() && !*end && std::isfinite(out.real);
    case UiFieldType::Bool:
        out.boolean = repr == "true";
        return prop.typeName == "Bool" && (out.boolean || repr == "false");
    case UiFieldType::Text:
        out.text = repr;
        return prop.typeName == "String";
    }
    return false;
}

[[nodiscard]] bool ValidBindingName(StringView name) noexcept {
    return !name.IsEmpty() && name.Size() < 64u && ValidFieldText(name);
}

[[nodiscard]] size_t SourceBucket(uint64_t id) noexcept { return (id ^ (id >> 32u)) & 255u; }

template <class Write>
Result<void> QueueBound(UiSystemImpl* impl, UiDocumentHandle doc, uint64_t id, ModelFieldKind kind,
                        Write write) noexcept {
    ContextSlot* ctx = impl ? impl->ResolveContext({doc.contextSlot, doc.contextGeneration}) : nullptr;
    if (!ctx || ctx->localeBlocked || !doc.IsValid() || doc != ctx->subscription ||
        !impl->ResolveDocumentHandle(*ctx, doc)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "expired UI subscription"));
    }
    bool found = false;
    for (auto* f = ctx->sources[SourceBucket(id)]; f; f = f->nextSource) {
        if (f->sourceId != id) {
            continue;
        }
        if (f->kind != kind) {
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "source type mismatch"));
        }
        if (!write(*f)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "UI text staging allocation failed"));
        }
        QueueField(*ctx, *f);
        found = true;
    }
    if (!found) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "unbound stable field"));
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_UI_NOINLINE Result<ModelFieldSlot*> PrepareModelFieldSlot(UiSystemImpl* impl,
                                                                             UiContextHandle context,
                                                                             StringView modelName, StringView fieldName,
                                                                             ModelFieldKind kind,
                                                                             DataModelSlot** outModel) noexcept {
    if (impl == nullptr) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u || impl->FindModelField(*model, fieldName) != nullptr) {
        return Result<ModelFieldSlot*>::Failure(
            MakeUiError(ErrorCode::AlreadyExists, "field empty or already registered", 4));
    }
    if (model->fieldCount >= kMaxFieldsPerModel || !model->fields.TryEmplaceBack()) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max fields reached", 5));
    }
    const uint32_t fIdx = model->fieldCount++;
    ModelFieldSlot& f = model->fields.Data()[fIdx];
    f.owner = model;
    f.used = true;
    f.name.Assign(fieldName);
    f.kind = kind;
    *outModel = model;
    return Result<ModelFieldSlot*>::Success(&f);
}

NOVA_UI_NOINLINE void RollbackModelFieldSlot(DataModelSlot& model) noexcept {
    model.fields.PopBack();
    --model.fieldCount;
}

NOVA_UI_NOINLINE void CommitModelFieldSlot(DataModelSlot& model, ModelFieldSlot& f, StringView fieldName) noexcept {
    auto& head = model.byName[HashStringView32(fieldName) & 255u];
    f.nextName = head;
    head = &f;
}

[[nodiscard]] NOVA_UI_NOINLINE Result<ModelFieldSlot*> ResolveMutableFieldSlot(UiSystemImpl* impl,
                                                                               UiContextHandle context,
                                                                               StringView modelName,
                                                                               StringView fieldName,
                                                                               ModelFieldKind expectedKind,
                                                                               ContextSlot** outCtx) noexcept {
    if (impl == nullptr) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++impl->globalLateEventsIgnored;
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    ModelFieldSlot* field = impl->FindModelField(*model, fieldName);
    if (field == nullptr) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::NotFound, "unregistered field rejected", 4));
    }
    if (field->kind != expectedKind) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::InvalidArgument, "field type mismatch", 5));
    }
    if (field->sourceId != 0) {
        return Result<ModelFieldSlot*>::Failure(MakeUiError(ErrorCode::InvalidState, "use document subscription"));
    }
    *outCtx = ctx;
    return Result<ModelFieldSlot*>::Success(field);
}

struct DataModelAccessTag {};

void ReleaseSingleDataModel(ContextSlot& ctx, DataModelSlot& model) noexcept {
    if (!model.used) {
        return;
    }
    ModelFieldSlot** pendingPtr = &ctx.pendingFields;
    while (*pendingPtr != nullptr) {
        if ((*pendingPtr)->owner == &model) {
            (*pendingPtr)->pending = false;
            *pendingPtr = (*pendingPtr)->nextPending;
        } else {
            pendingPtr = &(*pendingPtr)->nextPending;
        }
    }
    if (model.declared) {
        for (size_t bucket = 0u; bucket < ctx.sources.Size(); ++bucket) {
            ModelFieldSlot** srcPtr = &ctx.sources[bucket];
            while (*srcPtr != nullptr) {
                if ((*srcPtr)->owner == &model) {
                    *srcPtr = (*srcPtr)->nextSource;
                } else {
                    srcPtr = &(*srcPtr)->nextSource;
                }
            }
        }
    }
    if (ctx.rmlContext != nullptr) {
        (void)ctx.rmlContext->RemoveDataModel(Rml::String(model.name.CStr(), model.name.length));
    }
    model.constructor = Rml::DataModelConstructor{};
    model.handle = Rml::DataModelHandle{};
    model.fields.Reset();
    model.byName.Fill(nullptr);
    model.name.Clear();
    model.declared = false;
    model.fieldCount = 0u;
    model.actionCount = 0u;
    model.used = false;
}

void ReleaseBoundModels(ContextSlot& ctx) noexcept {
    ctx.sources.Fill(nullptr);
    for (size_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        ReleaseSingleDataModel(ctx, ctx.dataModels[i]);
    }
}

} // namespace

template <>
class UiLocaleConsumer<DataModelAccessTag, DataModelAccessTag> {
public:
    [[nodiscard]] static UiSystemImpl* GetImpl(UiSystem& ui) noexcept { return ui.m_impl; }
};

namespace {

void RemoveDataModelByName(UiSystem& ui, UiContextHandle context, StringView modelName) noexcept {
    if (modelName.IsEmpty()) {
        return;
    }
    UiSystemImpl* impl = UiLocaleConsumer<DataModelAccessTag, DataModelAccessTag>::GetImpl(ui);
    if (impl == nullptr || !impl->initialized) {
        return;
    }
    ContextSlot* ctx = impl->ResolveContext(context);
    if (ctx == nullptr) {
        return;
    }
    DataModelSlot* model = impl->FindDataModel(*ctx, modelName);
    if (model != nullptr) {
        ReleaseSingleDataModel(*ctx, *model);
    }
}

} // namespace

detail::DataModelSlot* UiSystemImpl::FindDataModel(detail::ContextSlot& ctx, StringView modelName) noexcept {
    for (uint32_t i = 0; i < detail::kMaxDataModelsPerContext; ++i) {
        if (ctx.dataModels[i].used && ctx.dataModels[i].name.Equals(modelName)) {
            return &ctx.dataModels[i];
        }
    }
    return nullptr;
}

detail::ModelFieldSlot* UiSystemImpl::FindModelField(detail::DataModelSlot& model, StringView fieldName) noexcept {
    for (auto* field = model.byName[detail::HashStringView32(fieldName) & 255u]; field; field = field->nextName) {
        if (field->name.Equals(fieldName)) {
            return field;
        }
    }
    return nullptr;
}

void UiSystemImpl::PushActionEvent(detail::ContextSlot& ctx, uint32_t actionId, StringView actionName,
                                   Rml::Event& event, const Rml::VariantList& args) noexcept {
    UiFixedText<64> srcId{};
    UiFixedText<64> winId{};
    Rml::Element* srcEl = event.GetCurrentElement();
    if (srcEl == nullptr) {
        srcEl = event.GetTargetElement();
    }
    if (srcEl != nullptr) {
        const Rml::String& id = srcEl->GetId();
        srcId.Assign(StringView(id.c_str(), id.size()));
        if (Rml::ElementDocument* ownerDoc = srcEl->GetOwnerDocument(); ownerDoc != nullptr) {
            const Rml::String docWinId = ownerDoc->GetAttribute<Rml::String>("data-window-id", "");
            if (!docWinId.empty()) {
                winId.Assign(StringView(docWinId.c_str(), docWinId.size()));
            } else {
                const Rml::String& docId = ownerDoc->GetId();
                winId.Assign(StringView(docId.c_str(), docId.size()));
            }
        }
    }

    for (uint32_t i = 0; i < ctx.stepDedupCount; ++i) {
        if (ctx.stepDedup[i].targetTick == ctx.targetTick && ctx.stepDedup[i].actionId == actionId &&
            ctx.stepDedup[i].sourceElementId.Equals(srcId.View())) {
            ++ctx.stats.duplicateActionEventsDropped;
            return;
        }
    }
    if (ctx.stepDedupCount < detail::kMaxStepDedup) {
        ctx.stepDedup[ctx.stepDedupCount].targetTick = ctx.targetTick;
        ctx.stepDedup[ctx.stepDedupCount].actionId = actionId;
        ctx.stepDedup[ctx.stepDedupCount].sourceElementId = srcId;
        ++ctx.stepDedupCount;
    }

    if (ctx.actionQueueCount >= detail::kMaxActionQueue) {
        return;
    }
    UiActionEvent ev{};
    ev.worldKey = ctx.worldKey;
    ev.targetTick = ctx.targetTick;
    ev.sourceSequence = ctx.nextSourceSequence++;
    ev.actionId = actionId;
    ev.entityRef = ctx.entityRef;
    ev.targetStage = UiDispatchStage::First;
    ev.windowId = winId;
    ev.actionName.Assign(actionName);
    ev.sourceElementId = srcId;

    if (!args.empty()) {
        const Rml::Variant& v = args[0];
        switch (v.GetType()) {
            case Rml::Variant::BOOL:
                ev.arg.type = UiActionArgType::Bool;
                ev.arg.boolValue = v.Get<bool>();
                break;
            case Rml::Variant::BYTE:
            case Rml::Variant::CHAR:
            case Rml::Variant::INT:
            case Rml::Variant::INT64:
            case Rml::Variant::UINT:
            case Rml::Variant::UINT64:
                ev.arg.type = UiActionArgType::Int64;
                ev.arg.intValue = v.Get<int64_t>();
                break;
            case Rml::Variant::FLOAT:
            case Rml::Variant::DOUBLE: {
                const double dv = v.Get<double>();
                if (!std::isfinite(dv)) {
                    ev.arg.type = UiActionArgType::Float64;
                    ev.arg.floatValue = 0.0;
                    break;
                }
                const double rounded = floor(dv);
                if (dv == rounded && dv >= -9007199254740992.0 && dv <= 9007199254740992.0) {
                    ev.arg.type = UiActionArgType::Int64;
                    ev.arg.intValue = static_cast<int64_t>(dv);
                    ev.arg.floatValue = dv;
                } else {
                    ev.arg.type = UiActionArgType::Float64;
                    ev.arg.floatValue = dv;
                }
                break;
            }
            case Rml::Variant::STRING: {
                ev.arg.type = UiActionArgType::Text;
                const Rml::String s = v.Get<Rml::String>();
                ev.arg.textValue.Assign(StringView(s.c_str(), s.size()));
                break;
            }
            default:
                break;
        }
    }

    ctx.actionQueue[ctx.actionQueueCount++] = ev;
}

Result<UiDocumentHandle> UiSystem::LoadBoundDocument(
    UiContextHandle context, StringView rml, StringView source, StringView expectedSha, StringView actualSha,
    Span<const UiProperty> properties, Span<const UiBinding> bindings, Span<const UiActionBinding> actions,
    UiBindingError& error) noexcept {
    using Load = Result<UiDocumentHandle>;
    error = {};
    error.document.Assign(source);
    auto reject = [](ErrorCode code, const char* message) { return Load::Failure(MakeUiError(code, message)); };
    if (expectedSha.Size() != 64 || expectedSha != actualSha) {
        return reject(ErrorCode::VersionMismatch, "UI schema digest mismatch");
    }
    for (size_t i = 0; i < expectedSha.Size(); ++i) {
        const char c = expectedSha[i];
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) {
            return reject(ErrorCode::VersionMismatch, "invalid schema digest");
        }
    }
    auto* ctx = m_impl ? m_impl->ResolveContext(context) : nullptr;
    if (!ctx) {
        return reject(ErrorCode::InvalidHandle, "invalid binding context");
    }
    Array<BindingDefault> defaults(m_impl->allocator);
    if (bindings.Size() > kMaxFieldsPerModel * kMaxDataModelsPerContext ||
        actions.Size() > kMaxActionsPerModel * kMaxDataModelsPerContext || !defaults.Reserve(bindings.Size())) {
        return reject(ErrorCode::OutOfCapacity, "binding table too large");
    }
    for (size_t i = 0; i < bindings.Size(); ++i) {
        const auto& b = bindings[i];
        error.id = b.id;
        error.field.Assign(b.variable);
        if (!b.id || !ValidBindingName(b.model) || !ValidBindingName(b.variable)) {
            return reject(ErrorCode::InvalidArgument, "invalid model variable");
        }
        for (size_t j = 0; j < i; ++j) {
            if (bindings[j].model == b.model && bindings[j].variable == b.variable) {
                return reject(ErrorCode::DuplicateKey, "multiple writers for UI variable");
            }
        }
        const UiProperty* found = nullptr;
        for (size_t p = 0; p < properties.Size(); ++p) {
            if (properties[p].id != b.id) {
                continue;
            }
            if (found) {
                return reject(ErrorCode::DuplicateKey, "ambiguous source field");
            }
            found = &properties[p];
        }
        if (!found) {
            return reject(ErrorCode::NotFound, "missing source field");
        }
        BindingDefault value;
        if (!ReadDefault(b, *found, value) || !defaults.TryPushBack(value)) {
            return reject(ErrorCode::IncompatibleContent, "unobservable field or incompatible type/default");
        }
    }
    for (size_t i = 0; i < actions.Size(); ++i) {
        const auto& a = actions[i];
        error.id = a.actionId;
        error.field.Assign(a.callback);
        if (!a.actionId || !ValidBindingName(a.model) || !ValidBindingName(a.callback)) {
            return reject(ErrorCode::InvalidArgument, "invalid UI action");
        }
        for (size_t j = 0; j < i; ++j) {
            if (actions[j].actionId == a.actionId ||
                (actions[j].model == a.model && actions[j].callback == a.callback)) {
                return reject(ErrorCode::DuplicateKey, "duplicate UI action");
            }
        }
        for (size_t j = 0; j < bindings.Size(); ++j) {
            if (bindings[j].model == a.model && bindings[j].variable == a.callback) {
                return reject(ErrorCode::DuplicateKey, "action conflicts with UI variable");
            }
        }
    }
    if (ctx->rmlContext->GetNumDocuments()) {
        return reject(ErrorCode::InvalidState, "use isolated candidate context");
    }
    for (size_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        if (ctx->dataModels[i].used && !ctx->dataModels[i].declared) {
            return reject(ErrorCode::InvalidState, "candidate context has explicit models");
        }
    }
    if (ctx->dataModels[0].used) {
        FinishFields(*ctx, false);
        ctx->rmlContext->Update();
        ReleaseBoundModels(*ctx);
    }

    for (size_t i = 0; i < bindings.Size() + actions.Size(); ++i) {
        const auto* b = i < bindings.Size() ? &bindings[i] : nullptr;
        const auto* a = b ? nullptr : &actions[i - bindings.Size()];
        const auto name = b ? b->model : a->model;
        error.field.Assign(b ? b->variable : a->callback);
        error.id = b ? b->id : a->actionId;
        auto result = m_impl->FindDataModel(*ctx, name) ? Result<void>::Success() : CreateDataModel(context, name);
        if (result.IsOk() && b) {
            const auto& v = defaults.Data()[i];
            switch (b->target) {
            case UiFieldType::Int32: result = RegisterFieldInt32(context, name, b->variable, v.integer); break;
            case UiFieldType::Bool: result = RegisterFieldBool(context, name, b->variable, v.boolean); break;
            case UiFieldType::Text: result = RegisterFieldText(context, name, b->variable, v.text); break;
            case UiFieldType::Float32: result = RegisterFieldFloat32(context, name, b->variable, v.real); break;
            }
            if (result.IsOk()) {
                auto& model = *m_impl->FindDataModel(*ctx, name);
                model.declared = true;
                auto& f = model.fields.Data()[model.fieldCount - 1];
                auto& head = ctx->sources[SourceBucket(b->id)];
                f.sourceId = b->id;
                f.nextSource = head;
                head = &f;
            }
        } else if (result.IsOk()) {
            m_impl->FindDataModel(*ctx, name)->declared = true;
            result = BindActionCallback(context, name, a->callback, a->actionId);
        }
        if (result.IsErr()) {
            ReleaseBoundModels(*ctx);
            return Load::Failure(result.GetError());
        }
    }
    const auto warnings = m_impl->systemInterface.WarningCount();
    auto loaded = LoadDocumentFromMemory(context, rml, source);
    if (!loaded || m_impl->systemInterface.WarningCount() != warnings) {
        if (loaded) {
            (void)CloseDocument(context, loaded.Value());
        }
        ctx->rmlContext->Update();
        ReleaseBoundModels(*ctx);
        return loaded ? reject(ErrorCode::CompileFailed, "RML binding warning") : loaded;
    }
    ctx->subscription = loaded.Value();
    error = {};
    return loaded;
}

void UiSystem::DiscardPendingFields(UiContextHandle context) noexcept {
    if (auto* ctx = m_impl ? m_impl->ResolveContext(context) : nullptr) {
        FinishFields(*ctx, false);
    }
}

Result<void> UiSystem::SetBoundText(UiDocumentHandle doc, uint64_t id, StringView value) noexcept {
    if (!ValidFieldText(value)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid UI text"));
    }
    return QueueBound(m_impl, doc, id, ModelFieldKind::Text,
                      [value](ModelFieldSlot& f) noexcept -> bool { return f.pendingText.TryAssign(value); });
}

Result<void> UiSystem::SetBoundInt32(UiDocumentHandle doc, uint64_t id, int32_t value) noexcept {
    return QueueBound(m_impl, doc, id, ModelFieldKind::Int32, [value](ModelFieldSlot& f) noexcept -> bool {
        f.pendingInt = value;
        return true;
    });
}

Result<void> UiSystem::SetBoundFloat32(UiDocumentHandle doc, uint64_t id, float value) noexcept {
    if (!std::isfinite(value)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite UI float rejected"));
    }
    return QueueBound(m_impl, doc, id, ModelFieldKind::Float32, [value](ModelFieldSlot& f) noexcept -> bool {
        f.pendingFloat = value;
        return true;
    });
}

Result<void> UiSystem::SetBoundBool(UiDocumentHandle doc, uint64_t id, bool value) noexcept {
    return QueueBound(m_impl, doc, id, ModelFieldKind::Bool, [value](ModelFieldSlot& f) noexcept -> bool {
        f.pendingBool = value;
        return true;
    });
}

Result<void> UiSystem::CreateDataModel(UiContextHandle context, StringView modelName) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (modelName.IsEmpty() || modelName.Size() >= 64u) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "empty data model name", 3));
    }
    if (m_impl->FindDataModel(*ctx, modelName) != nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "data model already exists", 4));
    }
    uint32_t freeIdx = kMaxDataModelsPerContext;
    for (uint32_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        if (!ctx->dataModels[i].used) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx >= kMaxDataModelsPerContext) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max data models reached", 5));
    }

    DataModelSlot& slot = ctx->dataModels[freeIdx];
    slot.fields = Array<ModelFieldSlot>(m_impl->allocator);
    if (!slot.fields.Reserve(kMaxFieldsPerModel)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "model storage unavailable"));
    }
    Rml::DataModelConstructor ctor = ctx->rmlContext->CreateDataModel(Rml::String(modelName.Data(), modelName.Size()));
    if (!ctor) {
        slot.fields.Reset();
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml CreateDataModel failed", 6));
    }

    slot.used = true;
    slot.name.Assign(modelName);
    slot.constructor = ctor;
    slot.byName.Fill(nullptr);
    slot.declared = false;
    slot.handle = ctor.GetModelHandle();
    slot.fieldCount = 0u;
    slot.actionCount = 0u;
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldInt32(UiContextHandle context, StringView modelName, StringView fieldName,
                                          int32_t initialValue) noexcept {
    DataModelSlot* model = nullptr;
    Result<ModelFieldSlot*> prep =
        PrepareModelFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Int32, &model);
    if (prep.IsErr()) {
        return prep.GetError();
    }
    ModelFieldSlot* fieldPtr = prep.Value();
    fieldPtr->intValue = initialValue;

    const bool bound = model->constructor.BindFunc(
        ToRmlStringSafe(fieldName),
        [fieldPtr](Rml::Variant& out) { out = fieldPtr->intValue; },
        [fieldPtr](const Rml::Variant& in) {
            if (fieldPtr->sourceId == 0) {
                fieldPtr->intValue = in.Get<int32_t>();
            }
        });
    if (!bound) {
        RollbackModelFieldSlot(*model);
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Int32 failed", 6));
    }
    CommitModelFieldSlot(*model, *fieldPtr, fieldName);
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldFloat32(UiContextHandle context, StringView modelName, StringView fieldName,
                                            float initialValue) noexcept {
    DataModelSlot* model = nullptr;
    Result<ModelFieldSlot*> prep =
        PrepareModelFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Float32, &model);
    if (prep.IsErr()) {
        return prep.GetError();
    }
    ModelFieldSlot* fieldPtr = prep.Value();
    fieldPtr->floatValue = initialValue;

    const bool bound = model->constructor.BindFunc(
        ToRmlStringSafe(fieldName),
        [fieldPtr](Rml::Variant& out) { out = fieldPtr->floatValue; },
        [fieldPtr](const Rml::Variant& in) {
            if (fieldPtr->sourceId == 0) {
                fieldPtr->floatValue = in.Get<float>();
            }
        });
    if (!bound) {
        RollbackModelFieldSlot(*model);
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Float32 failed", 6));
    }
    CommitModelFieldSlot(*model, *fieldPtr, fieldName);
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldBool(UiContextHandle context, StringView modelName, StringView fieldName,
                                         bool initialValue) noexcept {
    DataModelSlot* model = nullptr;
    Result<ModelFieldSlot*> prep =
        PrepareModelFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Bool, &model);
    if (prep.IsErr()) {
        return prep.GetError();
    }
    ModelFieldSlot* fieldPtr = prep.Value();
    fieldPtr->boolValue = initialValue;

    const bool bound = model->constructor.BindFunc(
        ToRmlStringSafe(fieldName),
        [fieldPtr](Rml::Variant& out) { out = fieldPtr->boolValue; },
        [fieldPtr](const Rml::Variant& in) {
            if (fieldPtr->sourceId == 0) {
                fieldPtr->boolValue = in.Get<bool>();
            }
        });
    if (!bound) {
        RollbackModelFieldSlot(*model);
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Bool failed", 6));
    }
    CommitModelFieldSlot(*model, *fieldPtr, fieldName);
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldText(UiContextHandle context, StringView modelName, StringView fieldName,
                                         StringView initialValue) noexcept {
    DataModelSlot* model = nullptr;
    Result<ModelFieldSlot*> prep =
        PrepareModelFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Text, &model);
    if (prep.IsErr()) {
        return prep.GetError();
    }
    if (!ValidFieldText(initialValue)) {
        RollbackModelFieldSlot(*model);
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid model text or capacity"));
    }
    ModelFieldSlot* fieldPtr = prep.Value();
    fieldPtr->textValue = String(m_impl->allocator);
    fieldPtr->pendingText = String(m_impl->allocator);
    if (!fieldPtr->textValue.TryAssign(initialValue)) {
        RollbackModelFieldSlot(*model);
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "model text allocation failed", 6));
    }

    const bool bound = model->constructor.BindFunc(
        ToRmlStringSafe(fieldName),
        [fieldPtr](Rml::Variant& out) { out = ToRmlStringSafe(fieldPtr->textValue.View()); },
        [fieldPtr](const Rml::Variant& in) {
            const Rml::String s = in.Get<Rml::String>();
            const StringView text(s.c_str(), s.size());
            if (fieldPtr->sourceId == 0 && ValidFieldText(text)) {
                (void)fieldPtr->textValue.TryAssign(text);
            }
        });
    if (!bound) {
        RollbackModelFieldSlot(*model);
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Text failed", 7));
    }
    CommitModelFieldSlot(*model, *fieldPtr, fieldName);
    return Result<void>::Success();
}

Result<void> UiSystem::BindActionCallback(UiContextHandle context, StringView modelName, StringView callbackName,
                                          uint32_t actionId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (callbackName.IsEmpty() || callbackName.Size() >= 64u || model->actionCount >= kMaxActionsPerModel) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid callback name or limit", 4));
    }
    UiFixedText<64> nameCopy{};
    nameCopy.Assign(callbackName);
    UiSystemImpl* impl = m_impl;
    const bool bound = model->constructor.BindEventCallback(
        Rml::String(callbackName.Data(), callbackName.Size()),
        [impl, context, actionId, nameCopy, declared = model->declared](Rml::DataModelHandle /*handle*/,
                                                                        Rml::Event& event,
                                                                        const Rml::VariantList& args) {
            ContextSlot* liveCtx = impl->ResolveContext(context);
            if (liveCtx == nullptr || liveCtx->localeBlocked || liveCtx->activeDocument == nullptr ||
                (declared && (!liveCtx->subscription.IsValid() || event.GetTargetElement() == nullptr ||
                              event.GetTargetElement()->GetOwnerDocument() != liveCtx->primaryDocument))) {
                ++impl->globalLateEventsIgnored;
                return;
            }
            impl->PushActionEvent(*liveCtx, actionId, nameCopy.View(), event, args);
        });
    if (!bound) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindEventCallback failed", 5));
    }
    ++model->actionCount;
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldInt32(UiContextHandle context, StringView modelName, StringView fieldName,
                                     int32_t value) noexcept {
    ContextSlot* ctx = nullptr;
    Result<ModelFieldSlot*> res =
        ResolveMutableFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Int32, &ctx);
    if (res.IsErr()) {
        return res.GetError();
    }
    res.Value()->pendingInt = value;
    QueueField(*ctx, *res.Value());
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldFloat32(UiContextHandle context, StringView modelName, StringView fieldName,
                                       float value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    if (!std::isfinite(value)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite UI float rejected", 6));
    }
    ContextSlot* ctx = nullptr;
    Result<ModelFieldSlot*> res =
        ResolveMutableFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Float32, &ctx);
    if (res.IsErr()) {
        return res.GetError();
    }
    res.Value()->pendingFloat = value;
    QueueField(*ctx, *res.Value());
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldBool(UiContextHandle context, StringView modelName, StringView fieldName,
                                    bool value) noexcept {
    ContextSlot* ctx = nullptr;
    Result<ModelFieldSlot*> res =
        ResolveMutableFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Bool, &ctx);
    if (res.IsErr()) {
        return res.GetError();
    }
    res.Value()->pendingBool = value;
    QueueField(*ctx, *res.Value());
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldText(UiContextHandle context, StringView modelName, StringView fieldName,
                                    StringView value) noexcept {
    ContextSlot* ctx = nullptr;
    Result<ModelFieldSlot*> res =
        ResolveMutableFieldSlot(m_impl, context, modelName, fieldName, ModelFieldKind::Text, &ctx);
    if (res.IsErr()) {
        return res.GetError();
    }
    if (!ValidFieldText(value)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid model text or capacity"));
    }
    if (!res.Value()->pendingText.TryAssign(value)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "model text staging OOM", 6));
    }
    QueueField(*ctx, *res.Value());
    return Result<void>::Success();
}

Result<void> UiSystem::SetDispatchContext(UiContextHandle context, uint64_t worldKey, uint64_t targetTick,
                                          uint64_t entityRef) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (ctx->worldKey != worldKey || ctx->entityRef != entityRef) {
        Unsubscribe(*ctx);
        ctx->actionQueueCount = 0;
        ctx->stepDedupCount = 0;
    }
    ctx->worldKey = worldKey;
    ctx->targetTick = targetTick;
    ctx->entityRef = entityRef;
    return Result<void>::Success();
}

Result<void> UiSystem::BeginStep(UiContextHandle context, uint64_t targetTick) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    ctx->targetTick = targetTick;
    ctx->stepDedupCount = 0u;
    return Result<void>::Success();
}

Span<const UiActionEvent> UiSystem::PendingActionEvents(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return Span<const UiActionEvent>{};
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    if (ctx == nullptr) {
        return Span<const UiActionEvent>{};
    }
    return Span<const UiActionEvent>(ctx->actionQueue.Data(), ctx->actionQueueCount);
}

size_t UiSystem::DrainActionEvents(UiContextHandle context, Span<UiActionEvent> outEvents) noexcept {
    if (!IsInitialized()) {
        return 0u;
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->actionQueueCount == 0u) {
        return 0u;
    }
    const size_t count =
        outEvents.Size() < ctx->actionQueueCount ? outEvents.Size() : static_cast<size_t>(ctx->actionQueueCount);
    for (size_t i = 0; i < count; ++i) {
        outEvents[i] = ctx->actionQueue[i];
    }
    const uint32_t remaining = ctx->actionQueueCount - static_cast<uint32_t>(count);
    for (uint32_t i = 0; i < remaining; ++i) {
        ctx->actionQueue[i] = ctx->actionQueue[i + count];
    }
    ctx->actionQueueCount = remaining;
    return count;
}

// ---- Virtualized List / Recycled Viewport-Window Data-Model Controller (C15) ----

struct UiVirtualizedListImpl {
    struct CachedSlotMirror {
        bool pushed = false;
        bool active = false;
        int32_t itemIndex = -1;
        bool selected = false;
        float offsetPx = 0.0f;
        UiFixedText<128> primaryText{};
        UiFixedText<128> secondaryText{};
        int32_t badgeValue = 0;
        bool dataDirty = true;
        bool hasAsyncOverride = false;
        uint64_t asyncOverrideGeneration = 0u;
        UiVirtualListItemData asyncOverride{};
    };

    AllocatorContext allocator{};
    bool initialized = false;
    float viewportHeightPx = 0.0f;
    float itemStridePx = 0.0f;
    uint32_t overscanRows = 0u;
    uint32_t poolCapacity = 0u;
    uint32_t totalItemCount = 0u;
    float scrollOffsetPx = 0.0f;
    int32_t selectedItemIndex = -1;
    uint64_t selectedItemKey = 0u;
    uint64_t revision = 0u;

    UiVirtualListRange range{};
    UiVirtualListStats stats{};
    Array<UiVirtualListRowBinding> poolBindings;
    Array<CachedSlotMirror> mirrors;

    // Optional RmlUi DataModel binding via UiSystem public API.
    UiSystem* uiSystem = nullptr;
    UiContextHandle context{};
    UiFixedText<64> modelName{};
    bool modelBound = false;
    UiVirtualListItemProviderFn itemProvider = nullptr;
    void* itemProviderUserData = nullptr;

    // Diff-suppressed summary field mirror.
    bool summaryPushed = false;
    int32_t lastTotalCount = -1;
    int32_t lastVisibleStart = -1;
    int32_t lastVisibleEnd = -1;
    int32_t lastRenderStart = -1;
    int32_t lastRenderEnd = -1;
    int32_t lastActiveSlots = -1;
    int32_t lastSelectedIndex = -2;
    float lastScrollOffsetPx = -1.0f;
    float lastTotalHeightPx = -1.0f;
    float lastTopSpacerPx = -1.0f;
    float lastBottomSpacerPx = -1.0f;

    explicit UiVirtualizedListImpl(AllocatorContext alloc) noexcept
        : allocator(alloc), poolBindings(alloc), mirrors(alloc) {}

    [[nodiscard]] static float ComputeTotalHeight(uint32_t itemCount, float stridePx) noexcept {
        return static_cast<float>(static_cast<double>(itemCount) * static_cast<double>(stridePx));
    }

    [[nodiscard]] static float ClampScroll(float requested, float maxScroll) noexcept {
        if (requested <= 0.0f || maxScroll <= 0.0f) {
            return 0.0f;
        }
        return requested > maxScroll ? maxScroll : requested;
    }

    [[nodiscard]] uint64_t ResolveItemKey(uint32_t itemIndex) const noexcept {
        if (itemProvider != nullptr) {
            UiVirtualListItemData item{};
            if (itemProvider(itemProviderUserData, itemIndex, item) && item.stableKey != 0u) {
                return item.stableKey;
            }
        }
        return static_cast<uint64_t>(itemIndex) + 1u;
    }

    void DeactivateSlot(uint32_t slotIndex) noexcept {
        UiVirtualListRowBinding& b = poolBindings.Data()[slotIndex];
        b.active = false;
        b.selected = false;
        b.isOverscan = false;
        b.itemIndex = 0u;
        b.itemKey = 0u;
        b.offsetPx = 0.0f;
        ++b.bindGeneration;
        if (b.bindGeneration == 0u) {
            b.bindGeneration = 1u;
        }
        CachedSlotMirror& m = mirrors.Data()[slotIndex];
        m.hasAsyncOverride = false;
        m.asyncOverrideGeneration = 0u;
        m.dataDirty = true;
    }

    void RecomputeWindow(bool markScrollUpdate) noexcept {
        const double totalHeightD = static_cast<double>(totalItemCount) * static_cast<double>(itemStridePx);
        const double maxScrollD = totalHeightD > static_cast<double>(viewportHeightPx)
                                      ? (totalHeightD - static_cast<double>(viewportHeightPx))
                                      : 0.0;
        const float totalHeight = static_cast<float>(totalHeightD);
        const float maxScroll = static_cast<float>(maxScrollD);
        scrollOffsetPx = ClampScroll(scrollOffsetPx, maxScroll);

        uint32_t visStart = 0u;
        uint32_t visEnd = 0u;
        uint32_t renStart = 0u;
        uint32_t renEnd = 0u;
        bool truncated = false;

        if (totalItemCount > 0u) {
            const double startRowD = std::floor(static_cast<double>(scrollOffsetPx) / static_cast<double>(itemStridePx));
            const double endRowD =
                std::ceil((static_cast<double>(scrollOffsetPx) + static_cast<double>(viewportHeightPx)) /
                          static_cast<double>(itemStridePx));
            visStart = startRowD <= 0.0 ? 0u
                                        : (startRowD >= static_cast<double>(totalItemCount)
                                               ? totalItemCount
                                               : static_cast<uint32_t>(startRowD));
            visEnd = endRowD <= 0.0 ? 0u
                                    : (endRowD >= static_cast<double>(totalItemCount) ? totalItemCount
                                                                                      : static_cast<uint32_t>(endRowD));
            if (visEnd < visStart) {
                visEnd = visStart;
            }
            renStart = visStart > overscanRows ? (visStart - overscanRows) : 0u;
            const uint64_t desiredEnd = static_cast<uint64_t>(visEnd) + static_cast<uint64_t>(overscanRows);
            renEnd = desiredEnd > static_cast<uint64_t>(totalItemCount) ? totalItemCount
                                                                        : static_cast<uint32_t>(desiredEnd);
            if (renEnd - renStart > poolCapacity) {
                // Keep visibleStart covered first when poolCapacity is smaller than visible + 2*overscan.
                if (visStart >= renStart) {
                    const uint32_t desiredSpan = visEnd - visStart;
                    if (desiredSpan >= poolCapacity) {
                        renStart = visStart;
                        renEnd = visStart + poolCapacity;
                    } else {
                        const uint32_t spare = poolCapacity - desiredSpan;
                        const uint32_t lead = spare / 2u;
                        renStart = visStart > lead ? (visStart - lead) : 0u;
                        renEnd = renStart + poolCapacity;
                        if (renEnd > totalItemCount) {
                            renEnd = totalItemCount;
                            renStart = renEnd > poolCapacity ? (renEnd - poolCapacity) : 0u;
                        }
                    }
                } else {
                    renEnd = renStart + poolCapacity;
                }
                truncated = true;
            }
        }

        // Track which modular pool slots are active in the new window using stack/in-place pass (zero allocs).
        for (uint32_t s = 0u; s < poolCapacity; ++s) {
            UiVirtualListRowBinding& b = poolBindings.Data()[s];
            const bool stillInWindow =
                b.active && (b.itemIndex >= renStart) && (b.itemIndex < renEnd) && ((b.itemIndex % poolCapacity) == s);
            if (!stillInWindow && b.active) {
                DeactivateSlot(s);
            }
        }

        for (uint32_t idx = renStart; idx < renEnd; ++idx) {
            const uint32_t slot = idx % poolCapacity;
            UiVirtualListRowBinding& b = poolBindings.Data()[slot];
            const bool isSel = (selectedItemIndex >= 0) && (static_cast<uint32_t>(selectedItemIndex) == idx);
            const bool isOver = (idx < visStart) || (idx >= visEnd);
            const float offset = static_cast<float>(static_cast<double>(idx) * static_cast<double>(itemStridePx));
            if (b.active && b.itemIndex == idx) {
                ++stats.slotPreservedHits;
                if (b.selected != isSel || b.offsetPx != offset) {
                    mirrors.Data()[slot].dataDirty = true;
                }
                b.selected = isSel;
                b.isOverscan = isOver;
                b.offsetPx = offset;
            } else {
                ++stats.slotRecycles;
                b.poolSlot = slot;
                b.itemIndex = idx;
                b.itemKey = isSel && selectedItemKey != 0u ? selectedItemKey : ResolveItemKey(idx);
                b.offsetPx = offset;
                b.active = true;
                b.selected = isSel;
                b.isOverscan = isOver;
                ++b.bindGeneration;
                if (b.bindGeneration == 0u) {
                    b.bindGeneration = 1u;
                }
                CachedSlotMirror& m = mirrors.Data()[slot];
                m.hasAsyncOverride = false;
                m.asyncOverrideGeneration = 0u;
                m.dataDirty = true;
            }
        }

        const uint32_t activeCount = renEnd - renStart;
        if (activeCount > stats.peakActiveSlots) {
            stats.peakActiveSlots = activeCount;
        }
        if (markScrollUpdate) {
            ++stats.scrollUpdates;
        }
        ++revision;

        range.totalItemCount = totalItemCount;
        range.visibleStart = visStart;
        range.visibleEnd = visEnd;
        range.renderStart = renStart;
        range.renderEnd = renEnd;
        range.activeSlotCount = activeCount;
        range.poolCapacity = poolCapacity;
        range.truncatedByPoolCap = truncated;
        range.viewportHeightPx = viewportHeightPx;
        range.itemStridePx = itemStridePx;
        range.scrollOffsetPx = scrollOffsetPx;
        range.maxScrollOffsetPx = maxScroll;
        range.totalHeightPx = totalHeight;
        range.topSpacerPx = static_cast<float>(static_cast<double>(renStart) * static_cast<double>(itemStridePx));
        range.bottomSpacerPx =
            static_cast<float>(static_cast<double>(totalItemCount - renEnd) * static_cast<double>(itemStridePx));
        range.selectedItemIndex = selectedItemIndex;
        range.selectedItemKey = selectedItemKey;
        range.revision = revision;
    }
};

UiVirtualizedListController::~UiVirtualizedListController() { Shutdown(); }

Result<void> UiVirtualizedListController::Initialize(const UiVirtualListConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "valid allocator required", 1));
    }
    if (!std::isfinite(config.viewportHeightPx) || config.viewportHeightPx <= 0.0f) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "viewportHeightPx must be > 0", 2));
    }
    if (!std::isfinite(config.itemStridePx) || config.itemStridePx <= 0.0f) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "itemStridePx must be > 0", 3));
    }
    if (config.overscanRows > kMaxOverscanRows) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "overscanRows exceeds limit", 4));
    }
    if (config.maxPoolRows > kMaxPoolRowsHardLimit) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "maxPoolRows exceeds hard limit", 5));
    }
    if (config.totalItemCount > static_cast<uint32_t>(INT32_MAX)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "totalItemCount exceeds INT32_MAX", 8));
    }

    uint32_t poolCap = config.maxPoolRows;
    if (poolCap == 0u) {
        const double visRows =
            std::ceil(static_cast<double>(config.viewportHeightPx) / static_cast<double>(config.itemStridePx)) + 1.0;
        const uint64_t desired =
            static_cast<uint64_t>(visRows) + static_cast<uint64_t>(config.overscanRows) * 2u;
        poolCap = desired == 0u ? 1u
                                : (desired > kMaxPoolRowsHardLimit ? kMaxPoolRowsHardLimit
                                                                   : static_cast<uint32_t>(desired));
    }

    void* mem = config.allocator.AllocateRaw(sizeof(UiVirtualizedListImpl), alignof(UiVirtualizedListImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "UiVirtualizedListImpl OOM", 6));
    }
    UiVirtualizedListImpl* impl = ::new (mem) UiVirtualizedListImpl(config.allocator);
    if (!impl->poolBindings.Reserve(poolCap) || !impl->mirrors.Reserve(poolCap)) {
        impl->~UiVirtualizedListImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiVirtualizedListImpl), alignof(UiVirtualizedListImpl));
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual list pool OOM", 7));
    }
    for (uint32_t i = 0u; i < poolCap; ++i) {
        UiVirtualListRowBinding b{};
        b.poolSlot = i;
        (void)impl->poolBindings.TryPushBack(b);
        (void)impl->mirrors.TryPushBack(UiVirtualizedListImpl::CachedSlotMirror{});
    }

    impl->initialized = true;
    impl->viewportHeightPx = config.viewportHeightPx;
    impl->itemStridePx = config.itemStridePx;
    impl->overscanRows = config.overscanRows;
    impl->poolCapacity = poolCap;
    impl->totalItemCount = config.totalItemCount;
    impl->stats.poolCapacity = poolCap;
    impl->RecomputeWindow(false);
    m_impl = impl;
    return Result<void>::Success();
}

void UiVirtualizedListController::Shutdown() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    UnbindDataModel();
    UiVirtualizedListImpl* impl = m_impl;
    m_impl = nullptr;
    const AllocatorContext alloc = impl->allocator;
    impl->~UiVirtualizedListImpl();
    alloc.DeallocateRaw(impl, sizeof(UiVirtualizedListImpl), alignof(UiVirtualizedListImpl));
}

bool UiVirtualizedListController::IsInitialized() const noexcept { return m_impl != nullptr && m_impl->initialized; }

Result<void> UiVirtualizedListController::BindToDataModel(const UiVirtualListModelBindingConfig& config) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (m_impl->modelBound) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "virtual list already bound to DataModel", 5));
    }
    if (config.uiSystem == nullptr || !config.uiSystem->IsInitialized() ||
        !config.uiSystem->IsContextAlive(config.context)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid UiSystem or context", 2));
    }
    if (config.modelName.IsEmpty() || config.modelName.Size() >= 64u) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid virtual list modelName", 3));
    }
    if (m_impl->poolCapacity > kMaxBoundPoolRows) {
        return Result<void>::Failure(
            MakeUiError(ErrorCode::OutOfCapacity, "poolCapacity exceeds DataModel bound slot limit (64)", 4));
    }

    UiSystem& ui = *config.uiSystem;
    const UiContextHandle ctx = config.context;
    const Result<void> createRes = ui.CreateDataModel(ctx, config.modelName);
    if (createRes.IsErr()) {
        return createRes;
    }

    auto abortBind = [&](const Error& err) noexcept -> Result<void> {
        RemoveDataModelByName(ui, ctx, config.modelName);
        return Result<void>::Failure(err);
    };

    // Register 11 list-level summary fields.
    const char* intSummaryNames[] = {"total_count",  "visible_start", "visible_end",   "render_start",
                                     "render_end",   "active_slots",  "selected_index"};
    for (const char* name : intSummaryNames) {
        const Result<void> r = ui.RegisterFieldInt32(ctx, config.modelName, StringView(name), 0);
        if (r.IsErr()) {
            return abortBind(r.GetError());
        }
    }
    const char* floatSummaryNames[] = {"scroll_offset_px", "total_height_px", "top_spacer_px", "bottom_spacer_px"};
    for (const char* name : floatSummaryNames) {
        const Result<void> r = ui.RegisterFieldFloat32(ctx, config.modelName, StringView(name), 0.0f);
        if (r.IsErr()) {
            return abortBind(r.GetError());
        }
    }

    // Register 7 bounded fields per recycled pool slot (11 + 64 * 7 = 459 <= 512).
    char fieldBuf[64]{};
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_active", static_cast<unsigned>(s));
        Result<void> r = ui.RegisterFieldBool(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), false);
        if (r.IsErr()) return abortBind(r.GetError());

        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_index", static_cast<unsigned>(s));
        r = ui.RegisterFieldInt32(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), -1);
        if (r.IsErr()) return abortBind(r.GetError());

        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_selected", static_cast<unsigned>(s));
        r = ui.RegisterFieldBool(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), false);
        if (r.IsErr()) return abortBind(r.GetError());

        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_offset_px", static_cast<unsigned>(s));
        r = ui.RegisterFieldFloat32(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), 0.0f);
        if (r.IsErr()) return abortBind(r.GetError());

        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_text", static_cast<unsigned>(s));
        r = ui.RegisterFieldText(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), StringView());
        if (r.IsErr()) return abortBind(r.GetError());

        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_subtext", static_cast<unsigned>(s));
        r = ui.RegisterFieldText(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), StringView());
        if (r.IsErr()) return abortBind(r.GetError());

        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_badge", static_cast<unsigned>(s));
        r = ui.RegisterFieldInt32(ctx, config.modelName, StringView(fieldBuf, static_cast<size_t>(n)), 0);
        if (r.IsErr()) return abortBind(r.GetError());
    }

    m_impl->uiSystem = config.uiSystem;
    m_impl->context = config.context;
    m_impl->modelName.Assign(config.modelName);
    m_impl->itemProvider = config.itemProvider;
    m_impl->itemProviderUserData = config.itemProviderUserData;
    m_impl->modelBound = true;
    m_impl->summaryPushed = false;
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        m_impl->mirrors.Data()[s].pushed = false;
        m_impl->mirrors.Data()[s].dataDirty = true;
    }
    const Result<uint32_t> syncRes = SyncDataModel();
    if (syncRes.IsErr()) {
        UnbindDataModel();
        return Result<void>::Failure(syncRes.GetError());
    }
    return Result<void>::Success();
}

void UiVirtualizedListController::UnbindDataModel() noexcept {
    if (!IsInitialized()) {
        return;
    }
    if (m_impl->modelBound && m_impl->uiSystem != nullptr && !m_impl->modelName.IsEmpty()) {
        RemoveDataModelByName(*m_impl->uiSystem, m_impl->context, m_impl->modelName.View());
    }
    m_impl->uiSystem = nullptr;
    m_impl->context = UiContextHandle{};
    m_impl->modelName.Clear();
    m_impl->modelBound = false;
    m_impl->summaryPushed = false;
}

bool UiVirtualizedListController::IsBoundToDataModel() const noexcept {
    return IsInitialized() && m_impl->modelBound;
}

void UiVirtualizedListController::SetItemProvider(UiVirtualListItemProviderFn provider, void* userData) noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->itemProvider = provider;
    m_impl->itemProviderUserData = userData;
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        UiVirtualListRowBinding& b = m_impl->poolBindings.Data()[s];
        if (b.active) {
            b.itemKey = m_impl->ResolveItemKey(b.itemIndex);
            ++b.bindGeneration;
            if (b.bindGeneration == 0u) {
                b.bindGeneration = 1u;
            }
        }
    }
    InvalidateAllItems();
}

Result<void> UiVirtualizedListController::SetTotalItemCount(uint32_t newTotalCount) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (newTotalCount > static_cast<uint32_t>(INT32_MAX)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "totalItemCount exceeds INT32_MAX", 2));
    }
    m_impl->totalItemCount = newTotalCount;
    if (m_impl->selectedItemIndex >= 0 && static_cast<uint32_t>(m_impl->selectedItemIndex) >= newTotalCount) {
        m_impl->selectedItemIndex = -1;
        m_impl->selectedItemKey = 0u;
    }
    ++m_impl->stats.itemCountChanges;
    m_impl->RecomputeWindow(false);
    return Result<void>::Success();
}

Result<void> UiVirtualizedListController::NotifyItemsInserted(uint32_t insertIndex, uint32_t insertCount) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (insertIndex > m_impl->totalItemCount) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "insertIndex out of range", 2));
    }
    if (insertCount == 0u) {
        return Result<void>::Success();
    }
    if (insertCount > (static_cast<uint32_t>(INT32_MAX) - m_impl->totalItemCount)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "item count overflow", 3));
    }
    m_impl->totalItemCount += insertCount;
    if (m_impl->selectedItemIndex >= 0 && static_cast<uint32_t>(m_impl->selectedItemIndex) >= insertIndex) {
        m_impl->selectedItemIndex += static_cast<int32_t>(insertCount);
    }
    // Invalidate and cleanly reset slots at or after insertIndex because their item payloads shifted.
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        if (m_impl->poolBindings.Data()[s].active && m_impl->poolBindings.Data()[s].itemIndex >= insertIndex) {
            m_impl->DeactivateSlot(s);
        }
    }
    ++m_impl->stats.itemCountChanges;
    m_impl->RecomputeWindow(false);
    return Result<void>::Success();
}

Result<void> UiVirtualizedListController::NotifyItemsRemoved(uint32_t removeIndex, uint32_t removeCount) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (removeIndex > m_impl->totalItemCount || removeCount > (m_impl->totalItemCount - removeIndex)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "remove range out of bounds", 2));
    }
    if (removeCount == 0u) {
        return Result<void>::Success();
    }
    const uint32_t removeEnd = removeIndex + removeCount;
    if (m_impl->selectedItemIndex >= 0) {
        const uint32_t sel = static_cast<uint32_t>(m_impl->selectedItemIndex);
        if (sel >= removeIndex && sel < removeEnd) {
            m_impl->selectedItemIndex = -1;
            m_impl->selectedItemKey = 0u;
        } else if (sel >= removeEnd) {
            m_impl->selectedItemIndex = static_cast<int32_t>(sel - removeCount);
        }
    }
    m_impl->totalItemCount -= removeCount;
    // Cleanly reset shifted/tail slots and bump per-slot bindGeneration (CORE-47 / G-02).
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        if (m_impl->poolBindings.Data()[s].active && m_impl->poolBindings.Data()[s].itemIndex >= removeIndex) {
            m_impl->DeactivateSlot(s);
        }
    }
    ++m_impl->stats.itemCountChanges;
    m_impl->RecomputeWindow(false);
    return Result<void>::Success();
}

Result<void> UiVirtualizedListController::SetScrollOffset(float scrollOffsetPx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (!std::isfinite(scrollOffsetPx)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite scrollOffsetPx rejected", 2));
    }
    m_impl->scrollOffsetPx = scrollOffsetPx;
    m_impl->RecomputeWindow(true);
    return Result<void>::Success();
}

Result<void> UiVirtualizedListController::ScrollBy(float deltaPx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (!std::isfinite(deltaPx)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite deltaPx rejected", 2));
    }
    return SetScrollOffset(m_impl->scrollOffsetPx + deltaPx);
}

Result<void> UiVirtualizedListController::ScrollToIndex(uint32_t itemIndex, UiVirtualListScrollAlign align) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (m_impl->totalItemCount == 0u || itemIndex >= m_impl->totalItemCount) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "itemIndex out of range", 2));
    }
    const double itemTop = static_cast<double>(itemIndex) * static_cast<double>(m_impl->itemStridePx);
    const double itemBottom = itemTop + static_cast<double>(m_impl->itemStridePx);
    double target = static_cast<double>(m_impl->scrollOffsetPx);
    switch (align) {
        case UiVirtualListScrollAlign::Top:
            target = itemTop;
            break;
        case UiVirtualListScrollAlign::Center:
            target = itemTop - (static_cast<double>(m_impl->viewportHeightPx) - static_cast<double>(m_impl->itemStridePx)) * 0.5;
            break;
        case UiVirtualListScrollAlign::Bottom:
            target = itemBottom - static_cast<double>(m_impl->viewportHeightPx);
            break;
        case UiVirtualListScrollAlign::Nearest:
        default:
            if (itemTop < target) {
                target = itemTop;
            } else if (itemBottom > target + static_cast<double>(m_impl->viewportHeightPx)) {
                target = itemBottom - static_cast<double>(m_impl->viewportHeightPx);
            }
            break;
    }
    return SetScrollOffset(static_cast<float>(target));
}

Result<void> UiVirtualizedListController::SetViewportHeight(float viewportHeightPx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (!std::isfinite(viewportHeightPx) || viewportHeightPx <= 0.0f) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "viewportHeightPx must be > 0", 2));
    }
    m_impl->viewportHeightPx = viewportHeightPx;
    ++m_impl->stats.resizeEvents;
    m_impl->RecomputeWindow(false);
    return Result<void>::Success();
}

Result<void> UiVirtualizedListController::SetItemStride(float itemStridePx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (!std::isfinite(itemStridePx) || itemStridePx <= 0.0f) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "itemStridePx must be > 0", 2));
    }
    m_impl->itemStridePx = itemStridePx;
    ++m_impl->stats.resizeEvents;
    m_impl->RecomputeWindow(false);
    return Result<void>::Success();
}

Result<void> UiVirtualizedListController::SelectIndex(int32_t itemIndex, uint64_t stableKey) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not initialized", 1));
    }
    if (itemIndex < 0) {
        ClearSelection();
        return Result<void>::Success();
    }
    if (static_cast<uint32_t>(itemIndex) >= m_impl->totalItemCount) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "selected itemIndex out of range", 2));
    }
    m_impl->selectedItemIndex = itemIndex;
    m_impl->selectedItemKey =
        stableKey != 0u ? stableKey : m_impl->ResolveItemKey(static_cast<uint32_t>(itemIndex));
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        UiVirtualListRowBinding& b = m_impl->poolBindings.Data()[s];
        if (!b.active) {
            continue;
        }
        const bool isSel = (static_cast<int32_t>(b.itemIndex) == itemIndex);
        if (b.selected != isSel) {
            b.selected = isSel;
            if (isSel) {
                b.itemKey = m_impl->selectedItemKey;
            }
            m_impl->mirrors.Data()[s].dataDirty = true;
        }
    }
    m_impl->range.selectedItemIndex = m_impl->selectedItemIndex;
    m_impl->range.selectedItemKey = m_impl->selectedItemKey;
    ++m_impl->revision;
    m_impl->range.revision = m_impl->revision;
    return Result<void>::Success();
}

void UiVirtualizedListController::ClearSelection() noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->selectedItemIndex = -1;
    m_impl->selectedItemKey = 0u;
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        if (m_impl->poolBindings.Data()[s].selected) {
            m_impl->poolBindings.Data()[s].selected = false;
            m_impl->mirrors.Data()[s].dataDirty = true;
        }
    }
    m_impl->range.selectedItemIndex = -1;
    m_impl->range.selectedItemKey = 0u;
    ++m_impl->revision;
    m_impl->range.revision = m_impl->revision;
}

void UiVirtualizedListController::InvalidateItem(uint32_t itemIndex) noexcept {
    if (!IsInitialized() || m_impl->poolCapacity == 0u) {
        return;
    }
    const uint32_t slot = itemIndex % m_impl->poolCapacity;
    if (m_impl->poolBindings.Data()[slot].active && m_impl->poolBindings.Data()[slot].itemIndex == itemIndex) {
        UiVirtualizedListImpl::CachedSlotMirror& m = m_impl->mirrors.Data()[slot];
        m.hasAsyncOverride = false;
        m.asyncOverrideGeneration = 0u;
        m.dataDirty = true;
    }
}

void UiVirtualizedListController::InvalidateAllItems() noexcept {
    if (!IsInitialized()) {
        return;
    }
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        UiVirtualizedListImpl::CachedSlotMirror& m = m_impl->mirrors.Data()[s];
        m.hasAsyncOverride = false;
        m.asyncOverrideGeneration = 0u;
        m.dataDirty = true;
    }
}

bool UiVirtualizedListController::TryCommitAsyncRowData(uint32_t slotIndex, uint64_t expectedBindGeneration,
                                                        const UiVirtualListItemData& itemData,
                                                        uint64_t expectedItemKey) noexcept {
    if (!IsInitialized()) {
        return false;
    }
    if (slotIndex >= m_impl->poolCapacity || expectedBindGeneration == 0u) {
        ++m_impl->stats.staleAsyncCommitsRejected;
        return false;
    }
    if (!ValidFieldText(itemData.primaryText.View()) || !ValidFieldText(itemData.secondaryText.View())) {
        ++m_impl->stats.staleAsyncCommitsRejected;
        return false;
    }
    UiVirtualListRowBinding& b = m_impl->poolBindings.Data()[slotIndex];
    if (!b.active || b.bindGeneration != expectedBindGeneration) {
        ++m_impl->stats.staleAsyncCommitsRejected;
        return false;
    }
    if (expectedItemKey != 0u && b.itemKey != expectedItemKey) {
        ++m_impl->stats.staleAsyncCommitsRejected;
        return false;
    }
    if (itemData.stableKey != 0u && b.itemKey != 0u && itemData.stableKey != b.itemKey) {
        ++m_impl->stats.staleAsyncCommitsRejected;
        return false;
    }

    UiVirtualizedListImpl::CachedSlotMirror& m = m_impl->mirrors.Data()[slotIndex];
    m.asyncOverride = itemData;
    if (m.asyncOverride.stableKey == 0u) {
        m.asyncOverride.stableKey = b.itemKey;
    }
    m.hasAsyncOverride = true;
    m.asyncOverrideGeneration = b.bindGeneration;
    m.dataDirty = true;
    ++m_impl->stats.asyncCommitsAccepted;
    return true;
}

Result<uint32_t> UiVirtualizedListController::SyncDataModel() noexcept {
    if (!IsInitialized() || !m_impl->modelBound || m_impl->uiSystem == nullptr) {
        return Result<uint32_t>::Failure(MakeUiError(ErrorCode::InvalidState, "virtual list not bound to DataModel", 1));
    }
    if (!m_impl->uiSystem->IsInitialized() || !m_impl->uiSystem->IsContextAlive(m_impl->context)) {
        return Result<uint32_t>::Failure(MakeUiError(ErrorCode::InvalidHandle, "bound UI context is no longer alive", 2));
    }

    UiSystem& ui = *m_impl->uiSystem;
    const UiContextHandle ctx = m_impl->context;
    const StringView model = m_impl->modelName.View();
    uint32_t writes = 0u;

    auto syncInt = [&](const char* name, int32_t& mirror, int32_t value) noexcept -> Result<void> {
        if (!m_impl->summaryPushed || mirror != value) {
            const Result<void> r = ui.SetFieldInt32(ctx, model, StringView(name), value);
            if (r.IsErr()) return r;
            mirror = value;
            ++writes;
        }
        return Result<void>::Success();
    };
    auto syncFloat = [&](const char* name, float& mirror, float value) noexcept -> Result<void> {
        if (!m_impl->summaryPushed || mirror != value) {
            const Result<void> r = ui.SetFieldFloat32(ctx, model, StringView(name), value);
            if (r.IsErr()) return r;
            mirror = value;
            ++writes;
        }
        return Result<void>::Success();
    };

    const UiVirtualListRange& rg = m_impl->range;
    Result<void> res = syncInt("total_count", m_impl->lastTotalCount, static_cast<int32_t>(rg.totalItemCount));
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncInt("visible_start", m_impl->lastVisibleStart, static_cast<int32_t>(rg.visibleStart));
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncInt("visible_end", m_impl->lastVisibleEnd, static_cast<int32_t>(rg.visibleEnd));
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncInt("render_start", m_impl->lastRenderStart, static_cast<int32_t>(rg.renderStart));
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncInt("render_end", m_impl->lastRenderEnd, static_cast<int32_t>(rg.renderEnd));
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncInt("active_slots", m_impl->lastActiveSlots, static_cast<int32_t>(rg.activeSlotCount));
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncInt("selected_index", m_impl->lastSelectedIndex, rg.selectedItemIndex);
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncFloat("scroll_offset_px", m_impl->lastScrollOffsetPx, rg.scrollOffsetPx);
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncFloat("total_height_px", m_impl->lastTotalHeightPx, rg.totalHeightPx);
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncFloat("top_spacer_px", m_impl->lastTopSpacerPx, rg.topSpacerPx);
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    res = syncFloat("bottom_spacer_px", m_impl->lastBottomSpacerPx, rg.bottomSpacerPx);
    if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
    m_impl->summaryPushed = true;

    char fieldBuf[64]{};
    for (uint32_t s = 0u; s < m_impl->poolCapacity; ++s) {
        UiVirtualizedListImpl::CachedSlotMirror& m = m_impl->mirrors.Data()[s];
        if (m.pushed && !m.dataDirty) {
            continue;
        }
        UiVirtualListRowBinding& b = m_impl->poolBindings.Data()[s];
        UiVirtualListItemData item{};
        if (b.active) {
            if (m.hasAsyncOverride && m.asyncOverrideGeneration == b.bindGeneration) {
                item = m.asyncOverride;
                if (item.stableKey != 0u) {
                    b.itemKey = item.stableKey;
                }
            } else {
                m.hasAsyncOverride = false;
                m.asyncOverrideGeneration = 0u;
                if (m_impl->itemProvider != nullptr) {
                    if (!m_impl->itemProvider(m_impl->itemProviderUserData, b.itemIndex, item)) {
                        item = UiVirtualListItemData{};
                    } else if (item.stableKey != 0u) {
                        b.itemKey = item.stableKey;
                    }
                }
            }
        } else {
            m.hasAsyncOverride = false;
            m.asyncOverrideGeneration = 0u;
        }

        const bool wantActive = b.active;
        const int32_t wantIdx = b.active ? static_cast<int32_t>(b.itemIndex) : -1;
        const bool wantSel = b.active && b.selected;
        const float wantOff = b.active ? b.offsetPx : 0.0f;
        const StringView wantText = b.active ? item.primaryText.View() : StringView();
        const StringView wantSub = b.active ? item.secondaryText.View() : StringView();
        const int32_t wantBadge = b.active ? item.badgeValue : 0;

        if (!m.pushed || m.active != wantActive) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_active", static_cast<unsigned>(s));
            res = ui.SetFieldBool(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantActive);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.active = wantActive;
            ++writes;
        }
        if (!m.pushed || m.itemIndex != wantIdx) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_index", static_cast<unsigned>(s));
            res = ui.SetFieldInt32(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantIdx);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.itemIndex = wantIdx;
            ++writes;
        }
        if (!m.pushed || m.selected != wantSel) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_selected", static_cast<unsigned>(s));
            res = ui.SetFieldBool(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantSel);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.selected = wantSel;
            ++writes;
        }
        if (!m.pushed || m.offsetPx != wantOff) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_offset_px", static_cast<unsigned>(s));
            res = ui.SetFieldFloat32(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantOff);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.offsetPx = wantOff;
            ++writes;
        }
        if (!m.pushed || !m.primaryText.Equals(wantText)) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_text", static_cast<unsigned>(s));
            res = ui.SetFieldText(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantText);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.primaryText.Assign(wantText);
            ++writes;
        }
        if (!m.pushed || !m.secondaryText.Equals(wantSub)) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_subtext", static_cast<unsigned>(s));
            res = ui.SetFieldText(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantSub);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.secondaryText.Assign(wantSub);
            ++writes;
        }
        if (!m.pushed || m.badgeValue != wantBadge) {
            const int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_badge", static_cast<unsigned>(s));
            res = ui.SetFieldInt32(ctx, model, StringView(fieldBuf, static_cast<size_t>(n)), wantBadge);
            if (res.IsErr()) return Result<uint32_t>::Failure(res.GetError());
            m.badgeValue = wantBadge;
            ++writes;
        }
        m.pushed = true;
        m.dataDirty = false;
    }

    ++m_impl->stats.modelSyncCalls;
    m_impl->stats.modelFieldWrites += writes;
    return Result<uint32_t>::Success(writes);
}

UiVirtualListRange UiVirtualizedListController::GetRange() const noexcept {
    return IsInitialized() ? m_impl->range : UiVirtualListRange{};
}

Span<const UiVirtualListRowBinding> UiVirtualizedListController::GetPoolBindings() const noexcept {
    if (!IsInitialized() || m_impl->poolBindings.IsEmpty()) {
        return Span<const UiVirtualListRowBinding>{};
    }
    return Span<const UiVirtualListRowBinding>(m_impl->poolBindings.Data(), m_impl->poolBindings.Size());
}

const UiVirtualListRowBinding* UiVirtualizedListController::FindBindingForItem(uint32_t itemIndex) const noexcept {
    if (!IsInitialized() || m_impl->poolCapacity == 0u) {
        return nullptr;
    }
    const uint32_t slot = itemIndex % m_impl->poolCapacity;
    const UiVirtualListRowBinding& b = m_impl->poolBindings.Data()[slot];
    return (b.active && b.itemIndex == itemIndex) ? &b : nullptr;
}

UiVirtualListStats UiVirtualizedListController::GetStats() const noexcept {
    return IsInitialized() ? m_impl->stats : UiVirtualListStats{};
}

// ---- Safe Rich-Text Inline Span Parser & RML Sanitizer (C15) ----

namespace {

enum class RichTextTagKind : uint8_t {
    Bold = 0,
    Italic = 1,
    Color = 2,
    Link = 3,
};

struct RichTextStyleFrame {
    RichTextTagKind kind = RichTextTagKind::Bold;
    UiThemeColor color{255u, 255u, 255u, 255u};
    UiFixedText<64> linkId{};
};

[[nodiscard]] bool IsAsciiHexDigit(char c, uint8_t& outNibble) noexcept {
    if (c >= '0' && c <= '9') {
        outNibble = static_cast<uint8_t>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        outNibble = static_cast<uint8_t>(10 + (c - 'a'));
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        outNibble = static_cast<uint8_t>(10 + (c - 'A'));
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseStrictHexRgb(StringView value, UiThemeColor& outColor) noexcept {
    if (value.Size() != 7u || value.Data() == nullptr || value.Data()[0] != '#') {
        return false;
    }
    uint8_t nib[6]{};
    for (size_t i = 0u; i < 6u; ++i) {
        if (!IsAsciiHexDigit(value.Data()[i + 1u], nib[i])) {
            return false;
        }
    }
    outColor.r = static_cast<uint8_t>((nib[0] << 4u) | nib[1]);
    outColor.g = static_cast<uint8_t>((nib[2] << 4u) | nib[3]);
    outColor.b = static_cast<uint8_t>((nib[4] << 4u) | nib[5]);
    outColor.a = 255u;
    return true;
}

[[nodiscard]] bool StartsWithCaseInsensitive(StringView text, const char* prefix, size_t prefixLen) noexcept {
    if (text.Size() < prefixLen || text.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < prefixLen; ++i) {
        char c = text.Data()[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != prefix[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsSafeRichTextIdentifier(StringView id) noexcept {
    if (id.IsEmpty() || id.Size() >= 64u || id.Data() == nullptr) {
        return false;
    }
    if (StartsWithCaseInsensitive(id, "javascript:", 11u) || StartsWithCaseInsensitive(id, "vbscript:", 9u) ||
        StartsWithCaseInsensitive(id, "data:", 5u)) {
        return false;
    }
    for (size_t i = 0u; i < id.Size(); ++i) {
        const char c = id.Data()[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == '.' || c == ':';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] size_t FloorUtf8Boundary(StringView text, size_t maxBytes) noexcept {
    if (maxBytes >= text.Size()) {
        return text.Size();
    }
    size_t pos = maxBytes;
    while (pos > 0u && (static_cast<uint8_t>(text.Data()[pos]) & 0xC0u) == 0x80u) {
        --pos;
    }
    return pos;
}

[[nodiscard]] bool AppendXmlEscaped(String& out, StringView text) noexcept {
    if (text.IsEmpty() || text.Data() == nullptr) {
        return true;
    }
    const char* data = text.Data();
    const size_t len = text.Size();
    size_t chunkStart = 0u;
    for (size_t i = 0u; i < len; ++i) {
        const char* replacement = nullptr;
        size_t repLen = 0u;
        switch (data[i]) {
            case '&':
                replacement = "&amp;";
                repLen = 5u;
                break;
            case '<':
                replacement = "&lt;";
                repLen = 4u;
                break;
            case '>':
                replacement = "&gt;";
                repLen = 4u;
                break;
            case '"':
                replacement = "&quot;";
                repLen = 6u;
                break;
            case '\'':
                replacement = "&#39;";
                repLen = 5u;
                break;
            default:
                break;
        }
        if (replacement != nullptr) {
            if (i > chunkStart && !out.TryAppend(StringView(data + chunkStart, i - chunkStart))) {
                return false;
            }
            if (!out.TryAppend(StringView(replacement, repLen))) {
                return false;
            }
            chunkStart = i + 1u;
        }
    }
    if (chunkStart < len && !out.TryAppend(StringView(data + chunkStart, len - chunkStart))) {
        return false;
    }
    return true;
}

void RecomputeActiveStyle(const RichTextStyleFrame* stack, uint32_t depth, UiRichTextStyleFlags& outFlags,
                          UiThemeColor& outColor, UiFixedText<64>& outLinkId) noexcept {
    outFlags = UiRichTextStyleFlags::None;
    outColor = UiThemeColor{255u, 255u, 255u, 255u};
    outLinkId.Clear();
    for (uint32_t i = 0u; i < depth; ++i) {
        switch (stack[i].kind) {
            case RichTextTagKind::Bold:
                outFlags = outFlags | UiRichTextStyleFlags::Bold;
                break;
            case RichTextTagKind::Italic:
                outFlags = outFlags | UiRichTextStyleFlags::Italic;
                break;
            case RichTextTagKind::Color:
                outFlags = outFlags | UiRichTextStyleFlags::HasColor;
                outColor = stack[i].color;
                break;
            case RichTextTagKind::Link:
                outFlags = outFlags | UiRichTextStyleFlags::HasLink;
                outLinkId = stack[i].linkId;
                break;
        }
    }
}

} // namespace

Result<void> ParseSafeRichText(StringView markupUtf8, AllocatorContext allocator, UiRichTextDocument& outDoc,
                               const UiRichTextParseOptions* options) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "valid allocator required", 1));
    }
    if (!markupUtf8.IsEmpty() && markupUtf8.Data() == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "null markup buffer", 2));
    }
    if (!ValidateUtf8(markupUtf8.Data(), markupUtf8.Size()).IsValid() ||
        (!markupUtf8.IsEmpty() && memchr(markupUtf8.Data(), 0, markupUtf8.Size()) != nullptr)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid UTF-8 rich text", 3));
    }

    UiRichTextParseOptions opts{};
    if (options != nullptr) {
        opts = *options;
    }
    if (opts.maxSpans == 0u) {
        opts.maxSpans = UiRichTextParseOptions::kDefaultMaxSpans;
    } else if (opts.maxSpans > UiRichTextParseOptions::kHardMaxSpans) {
        opts.maxSpans = UiRichTextParseOptions::kHardMaxSpans;
    }
    if (opts.maxDepth == 0u) {
        opts.maxDepth = UiRichTextParseOptions::kDefaultMaxDepth;
    } else if (opts.maxDepth > UiRichTextParseOptions::kHardMaxDepth) {
        opts.maxDepth = UiRichTextParseOptions::kHardMaxDepth;
    }
    if (opts.maxInputBytes == 0u) {
        opts.maxInputBytes = UiRichTextParseOptions::kDefaultMaxInputBytes;
    } else if (opts.maxInputBytes > UiRichTextParseOptions::kHardMaxInputBytes) {
        opts.maxInputBytes = UiRichTextParseOptions::kHardMaxInputBytes;
    }

    outDoc = UiRichTextDocument(allocator);
    if (markupUtf8.IsEmpty()) {
        return Result<void>::Success();
    }

    size_t parseLen = markupUtf8.Size();
    if (parseLen > opts.maxInputBytes) {
        parseLen = FloorUtf8Boundary(markupUtf8, opts.maxInputBytes);
        outDoc.inputTruncated = true;
    }
    const StringView input(markupUtf8.Data(), parseLen);

    RichTextStyleFrame styleStack[UiRichTextParseOptions::kHardMaxDepth]{};
    uint32_t stackDepth = 0u;
    UiRichTextStyleFlags curStyle = UiRichTextStyleFlags::None;
    UiThemeColor curColor{255u, 255u, 255u, 255u};
    UiFixedText<64> curLinkId{};

    UiRichTextSpan pending{};
    bool hasPending = false;

    auto pushCompletedSpan = [&](const UiRichTextSpan& span) noexcept -> Result<void> {
        if (outDoc.spans.Size() >= opts.maxSpans) {
            outDoc.spanCapReached = true;
            ++outDoc.droppedSpanCount;
            return Result<void>::Success();
        }
        if (outDoc.spans.Size() == outDoc.spans.Capacity()) {
            const size_t nextCap = outDoc.spans.Capacity() == 0u
                                       ? (opts.maxSpans < 16u ? opts.maxSpans : 16u)
                                       : (outDoc.spans.Capacity() * 2u < opts.maxSpans ? outDoc.spans.Capacity() * 2u
                                                                                        : opts.maxSpans);
            if (!outDoc.spans.Reserve(nextCap)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text span allocation failed", 4));
            }
        }
        if (!outDoc.spans.TryPushBack(span)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text span push failed", 5));
        }
        return Result<void>::Success();
    };

    auto flushPending = [&]() noexcept -> Result<void> {
        if (!hasPending || pending.text.IsEmpty()) {
            hasPending = false;
            pending = UiRichTextSpan{};
            return Result<void>::Success();
        }
        Result<void> r = pushCompletedSpan(pending);
        hasPending = false;
        pending = UiRichTextSpan{};
        return r;
    };

    auto appendTextSlice = [&](size_t srcOffset, StringView slice) noexcept -> Result<void> {
        size_t pos = 0u;
        while (pos < slice.Size()) {
            if (!hasPending) {
                pending = UiRichTextSpan{};
                pending.style = curStyle;
                pending.color = curColor;
                pending.linkId = curLinkId;
                pending.sourceOffset = static_cast<uint32_t>(srcOffset + pos);
                pending.sourceLength = 0u;
                hasPending = true;
            }
            const size_t avail = (sizeof(pending.text.data) - 1u) - static_cast<size_t>(pending.text.length);
            if (avail == 0u) {
                Result<void> r = flushPending();
                if (r.IsErr()) return r;
                continue;
            }
            const StringView rem(slice.Data() + pos, slice.Size() - pos);
            size_t chunkLen = rem.Size() <= avail ? rem.Size() : FloorUtf8Boundary(rem, avail);
            if (chunkLen == 0u) {
                // Current pending span cannot fit the next multi-byte UTF-8 sequence; flush and start fresh.
                Result<void> r = flushPending();
                if (r.IsErr()) return r;
                continue;
            }
            pending.text.Append(StringView(rem.Data(), chunkLen));
            pending.sourceLength += static_cast<uint32_t>(chunkLen);
            pos += chunkLen;
        }
        return Result<void>::Success();
    };

    auto closeTagKind = [&](RichTextTagKind kind) noexcept -> bool {
        for (int32_t idx = static_cast<int32_t>(stackDepth) - 1; idx >= 0; --idx) {
            if (styleStack[idx].kind == kind) {
                if (static_cast<uint32_t>(idx) + 1u != stackDepth) {
                    ++outDoc.malformedTagCount;
                }
                for (uint32_t shift = static_cast<uint32_t>(idx); shift + 1u < stackDepth; ++shift) {
                    styleStack[shift] = styleStack[shift + 1u];
                }
                --stackDepth;
                RecomputeActiveStyle(styleStack, stackDepth, curStyle, curColor, curLinkId);
                return true;
            }
        }
        return false;
    };

    size_t i = 0u;
    while (i < input.Size()) {
        if (input.Data()[i] != '[') {
            const size_t start = i;
            while (i < input.Size() && input.Data()[i] != '[') {
                ++i;
            }
            Result<void> r = appendTextSlice(start, StringView(input.Data() + start, i - start));
            if (r.IsErr()) return r;
            continue;
        }

        // Scan for a matching ']' within a reasonable tag bound; abort early on nested '[' or newline.
        constexpr size_t kMaxTagScanBytes = 96u;
        size_t closeBracket = input.Size();
        const size_t scanLimit = (i + kMaxTagScanBytes) < input.Size() ? (i + kMaxTagScanBytes) : input.Size();
        for (size_t j = i + 1u; j < scanLimit; ++j) {
            const char c = input.Data()[j];
            if (c == ']') {
                closeBracket = j;
                break;
            }
            if (c == '[' || c == '\n' || c == '\r') {
                break;
            }
        }

        if (closeBracket >= input.Size()) {
            // Unclosed '[' bracket -> treat '[' literally as plain text.
            ++outDoc.malformedTagCount;
            Result<void> r = appendTextSlice(i, StringView(input.Data() + i, 1u));
            if (r.IsErr()) return r;
            ++i;
            continue;
        }

        const StringView tagBody(input.Data() + i + 1u, closeBracket - (i + 1u));
        const StringView rawTag(input.Data() + i, (closeBracket - i) + 1u);

        bool handledTag = false;
        bool emitLiterally = false;

        if (tagBody == StringView("b")) {
            handledTag = true;
            Result<void> r = flushPending();
            if (r.IsErr()) return r;
            if (stackDepth < opts.maxDepth) {
                styleStack[stackDepth] = RichTextStyleFrame{RichTextTagKind::Bold, UiThemeColor{}, UiFixedText<64>{}};
                ++stackDepth;
                if (stackDepth > outDoc.maxObservedDepth) {
                    outDoc.maxObservedDepth = stackDepth;
                }
                RecomputeActiveStyle(styleStack, stackDepth, curStyle, curColor, curLinkId);
            } else {
                outDoc.depthCapReached = true;
                ++outDoc.malformedTagCount;
            }
        } else if (tagBody == StringView("/b")) {
            Result<void> r = flushPending();
            if (r.IsErr()) return r;
            if (closeTagKind(RichTextTagKind::Bold)) {
                handledTag = true;
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else if (tagBody == StringView("i")) {
            handledTag = true;
            Result<void> r = flushPending();
            if (r.IsErr()) return r;
            if (stackDepth < opts.maxDepth) {
                styleStack[stackDepth] = RichTextStyleFrame{RichTextTagKind::Italic, UiThemeColor{}, UiFixedText<64>{}};
                ++stackDepth;
                if (stackDepth > outDoc.maxObservedDepth) {
                    outDoc.maxObservedDepth = stackDepth;
                }
                RecomputeActiveStyle(styleStack, stackDepth, curStyle, curColor, curLinkId);
            } else {
                outDoc.depthCapReached = true;
                ++outDoc.malformedTagCount;
            }
        } else if (tagBody == StringView("/i")) {
            Result<void> r = flushPending();
            if (r.IsErr()) return r;
            if (closeTagKind(RichTextTagKind::Italic)) {
                handledTag = true;
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else if (tagBody.Size() > 6u && memcmp(tagBody.Data(), "color=", 6u) == 0) {
            const StringView colorVal(tagBody.Data() + 6u, tagBody.Size() - 6u);
            UiThemeColor parsedColor{};
            if (ParseStrictHexRgb(colorVal, parsedColor)) {
                handledTag = true;
                Result<void> r = flushPending();
                if (r.IsErr()) return r;
                if (stackDepth < opts.maxDepth) {
                    styleStack[stackDepth] = RichTextStyleFrame{RichTextTagKind::Color, parsedColor, UiFixedText<64>{}};
                    ++stackDepth;
                    if (stackDepth > outDoc.maxObservedDepth) {
                        outDoc.maxObservedDepth = stackDepth;
                    }
                    RecomputeActiveStyle(styleStack, stackDepth, curStyle, curColor, curLinkId);
                } else {
                    outDoc.depthCapReached = true;
                    ++outDoc.malformedTagCount;
                }
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else if (tagBody == StringView("/color")) {
            Result<void> r = flushPending();
            if (r.IsErr()) return r;
            if (closeTagKind(RichTextTagKind::Color)) {
                handledTag = true;
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else if (tagBody.Size() > 5u && memcmp(tagBody.Data(), "link=", 5u) == 0) {
            const StringView linkVal(tagBody.Data() + 5u, tagBody.Size() - 5u);
            if (IsSafeRichTextIdentifier(linkVal)) {
                handledTag = true;
                Result<void> r = flushPending();
                if (r.IsErr()) return r;
                if (stackDepth < opts.maxDepth) {
                    RichTextStyleFrame frame{};
                    frame.kind = RichTextTagKind::Link;
                    frame.linkId.Assign(linkVal);
                    styleStack[stackDepth] = frame;
                    ++stackDepth;
                    if (stackDepth > outDoc.maxObservedDepth) {
                        outDoc.maxObservedDepth = stackDepth;
                    }
                    RecomputeActiveStyle(styleStack, stackDepth, curStyle, curColor, curLinkId);
                } else {
                    outDoc.depthCapReached = true;
                    ++outDoc.malformedTagCount;
                }
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else if (tagBody == StringView("/link")) {
            Result<void> r = flushPending();
            if (r.IsErr()) return r;
            if (closeTagKind(RichTextTagKind::Link)) {
                handledTag = true;
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else if (tagBody.Size() > 5u && memcmp(tagBody.Data(), "icon=", 5u) == 0) {
            const StringView iconVal(tagBody.Data() + 5u, tagBody.Size() - 5u);
            if (IsSafeRichTextIdentifier(iconVal)) {
                handledTag = true;
                Result<void> r = flushPending();
                if (r.IsErr()) return r;
                UiRichTextSpan iconSpan{};
                iconSpan.style = UiRichTextStyleFlags::IsIcon;
                if (HasRichTextStyle(curStyle, UiRichTextStyleFlags::HasLink)) {
                    iconSpan.style = iconSpan.style | UiRichTextStyleFlags::HasLink;
                    iconSpan.linkId = curLinkId;
                }
                iconSpan.iconId.Assign(iconVal);
                iconSpan.sourceOffset = static_cast<uint32_t>(i);
                iconSpan.sourceLength = static_cast<uint32_t>(rawTag.Size());
                r = pushCompletedSpan(iconSpan);
                if (r.IsErr()) return r;
            } else {
                ++outDoc.malformedTagCount;
                emitLiterally = true;
            }
        } else {
            ++outDoc.malformedTagCount;
            emitLiterally = true;
        }

        if (!handledTag || emitLiterally) {
            Result<void> r = appendTextSlice(i, rawTag);
            if (r.IsErr()) return r;
        }
        i = closeBracket + 1u;
    }

    Result<void> flushRes = flushPending();
    if (flushRes.IsErr()) {
        return flushRes;
    }
    outDoc.unclosedTagCount = stackDepth;
    return Result<void>::Success();
}

Result<void> RenderRichTextToSafeRml(const UiRichTextDocument& doc, String& outRml) noexcept {
    outRml.Clear();
    for (size_t i = 0u; i < doc.spans.Size(); ++i) {
        const UiRichTextSpan& span = doc.spans.Data()[i];
        if (span.IsIcon()) {
            if (!IsSafeRichTextIdentifier(span.iconId.View())) {
                return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "unsafe rich-text iconId", 1));
            }
            const bool hasLink = span.HasLink() && IsSafeRichTextIdentifier(span.linkId.View());
            if (!outRml.TryAppend(StringView(hasLink ? "<span class=\"rt-icon rt-link\" data-icon-id=\""
                                                     : "<span class=\"rt-icon\" data-icon-id=\"")) ||
                !outRml.TryAppend(span.iconId.View()) || !outRml.TryAppend(StringView("\""))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 2));
            }
            if (hasLink) {
                if (!outRml.TryAppend(StringView(" data-link-id=\"")) || !outRml.TryAppend(span.linkId.View()) ||
                    !outRml.TryAppend(StringView("\""))) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 3));
                }
            }
            if (!outRml.TryAppend(StringView("></span>"))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 4));
            }
            continue;
        }

        const bool isBold = span.IsBold();
        const bool isItalic = span.IsItalic();
        const bool hasColor = span.HasColor();
        const bool hasLink = span.HasLink();
        if (hasLink && !IsSafeRichTextIdentifier(span.linkId.View())) {
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "unsafe rich-text linkId", 5));
        }

        if (!isBold && !isItalic && !hasColor && !hasLink) {
            if (!AppendXmlEscaped(outRml, span.text.View())) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML escape OOM", 6));
            }
            continue;
        }

        if (!outRml.TryAppend(StringView("<span"))) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 7));
        }

        if (isBold || isItalic || hasLink) {
            if (!outRml.TryAppend(StringView(" class=\""))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 8));
            }
            bool needSpace = false;
            if (isBold) {
                if (!outRml.TryAppend(StringView("rt-b"))) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 9));
                }
                needSpace = true;
            }
            if (isItalic) {
                if (!outRml.TryAppend(StringView(needSpace ? " rt-i" : "rt-i"))) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 10));
                }
                needSpace = true;
            }
            if (hasLink) {
                if (!outRml.TryAppend(StringView(needSpace ? " rt-link" : "rt-link"))) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 11));
                }
            }
            if (!outRml.TryAppend(StringView("\""))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 12));
            }
        }

        if (isBold || isItalic || hasColor) {
            if (!outRml.TryAppend(StringView(" style=\""))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 13));
            }
            if (isBold && !outRml.TryAppend(StringView("font-weight: bold;"))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 14));
            }
            if (isItalic && !outRml.TryAppend(StringView("font-style: italic;"))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 15));
            }
            if (hasColor) {
                char colorCss[32]{};
                const int n = snprintf(colorCss, sizeof(colorCss), "color: #%02x%02x%02x;",
                                       static_cast<unsigned>(span.color.r), static_cast<unsigned>(span.color.g),
                                       static_cast<unsigned>(span.color.b));
                if (!outRml.TryAppend(StringView(colorCss, static_cast<size_t>(n)))) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 16));
                }
            }
            if (!outRml.TryAppend(StringView("\""))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 17));
            }
        }

        if (hasLink) {
            if (!outRml.TryAppend(StringView(" data-link-id=\"")) || !outRml.TryAppend(span.linkId.View()) ||
                !outRml.TryAppend(StringView("\""))) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 18));
            }
        }

        if (!outRml.TryAppend(StringView(">")) || !AppendXmlEscaped(outRml, span.text.View()) ||
            !outRml.TryAppend(StringView("</span>"))) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "rich-text RML append OOM", 19));
        }
    }
    return Result<void>::Success();
}

Result<void> RenderRichTextToSafeRml(StringView markupUtf8, AllocatorContext allocator, String& outRml,
                                     const UiRichTextParseOptions* options) noexcept {
    UiRichTextDocument doc(allocator);
    Result<void> parseRes = ParseSafeRichText(markupUtf8, allocator, doc, options);
    if (parseRes.IsErr()) {
        return parseRes;
    }
    return RenderRichTextToSafeRml(doc, outRml);
}

// ---- Virtualized Chat Log & Input History Controller (C15) ----

struct UiChatLogImpl {
    AllocatorContext allocator{};
    bool initialized = false;

    uint32_t maxMessages = 0u;
    uint32_t maxInputHistory = 0u;
    float bottomStickyEpsilonPx = 2.0f;

    // Pre-allocated bounded ring buffer for chat messages (zero steady-state allocs).
    Array<UiChatMessage> ring;
    uint32_t ringHead = 0u;
    uint32_t ringCount = 0u;
    uint64_t nextMessageId = 1u;
    uint64_t totalPushed = 0u;
    uint64_t evictedCount = 0u;

    // Pre-allocated O(1) chronological ring buffer of filtered slot indices into `ring`.
    Array<uint32_t> filteredRing;
    uint32_t filteredHead = 0u;
    uint32_t filteredCount = 0u;
    uint32_t channelFilterMask = 0xFFFFFFFFu;

    bool pinnedToBottom = true;
    uint32_t unreadCount = 0u;

    UiVirtualizedListController virtualList{};

    // Pre-allocated bounded ring buffer for input history + draft preservation.
    Array<UiFixedText<256>> historyRing;
    uint32_t historyHead = 0u;
    uint32_t historyCount = 0u;
    int32_t historyCursor = -1;
    UiFixedText<256> savedDraft{};

    explicit UiChatLogImpl(AllocatorContext alloc) noexcept
        : allocator(alloc), ring(alloc), filteredRing(alloc), historyRing(alloc) {}

    [[nodiscard]] const UiChatMessage* GetFilteredMessageAt(uint32_t filteredIdx) const noexcept {
        if (filteredIdx >= filteredCount || maxMessages == 0u) {
            return nullptr;
        }
        const uint32_t fPos = (filteredHead + filteredIdx) % maxMessages;
        const uint32_t slot = filteredRing.Data()[fPos];
        return &ring.Data()[slot];
    }

    [[nodiscard]] const UiFixedText<256>& GetHistoryFromNewest(uint32_t offsetFromNewest) const noexcept {
        const uint32_t chronologicalOffset = (historyCount - 1u) - offsetFromNewest;
        const uint32_t slot = (historyHead + chronologicalOffset) % maxInputHistory;
        return historyRing.Data()[slot];
    }

    void RebuildFilteredRing() noexcept {
        filteredHead = 0u;
        filteredCount = 0u;
        for (uint32_t i = 0u; i < ringCount; ++i) {
            const uint32_t slot = (ringHead + i) % maxMessages;
            if ((ring.Data()[slot].channelBit & channelFilterMask) != 0u) {
                filteredRing.Data()[filteredCount++] = slot;
            }
        }
    }

    void RefreshPinStateFromScroll() noexcept {
        const UiVirtualListRange rg = virtualList.GetRange();
        const bool atBottom = (rg.maxScrollOffsetPx <= 0.0f) ||
                              (rg.scrollOffsetPx >= (rg.maxScrollOffsetPx - bottomStickyEpsilonPx));
        pinnedToBottom = atBottom;
        if (pinnedToBottom) {
            unreadCount = 0u;
        }
    }

    static bool ProvideChatVirtualItem(void* userData, uint32_t itemIndex, UiVirtualListItemData& outItem) noexcept {
        const UiChatLogImpl* self = static_cast<const UiChatLogImpl*>(userData);
        if (self == nullptr) {
            return false;
        }
        const UiChatMessage* msg = self->GetFilteredMessageAt(itemIndex);
        if (msg == nullptr) {
            return false;
        }
        outItem.stableKey = msg->messageId;
        outItem.primaryText.Clear();
        if (!msg->sender.IsEmpty()) {
            outItem.primaryText.Append(msg->sender.View());
            outItem.primaryText.Append(StringView(": "));
        }
        outItem.primaryText.Append(msg->rawText.View());
        outItem.secondaryText.Assign(msg->sender.View());
        outItem.badgeValue = static_cast<int32_t>(msg->channelBit);
        outItem.enabled = true;
        return true;
    }
};

UiChatLogController::~UiChatLogController() { Shutdown(); }

Result<void> UiChatLogController::Initialize(const UiChatLogConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "valid allocator required", 1));
    }
    if (config.maxMessages == 0u || config.maxMessages > kMaxMessagesHardLimit) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "maxMessages out of bounds", 2));
    }
    if (config.maxInputHistory > kMaxInputHistoryHardLimit) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "maxInputHistory exceeds limit", 3));
    }
    if (!std::isfinite(config.bottomStickyEpsilonPx) || config.bottomStickyEpsilonPx < 0.0f) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "bottomStickyEpsilonPx must be >= 0", 4));
    }

    void* mem = config.allocator.AllocateRaw(sizeof(UiChatLogImpl), alignof(UiChatLogImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "UiChatLogImpl OOM", 5));
    }
    UiChatLogImpl* impl = ::new (mem) UiChatLogImpl(config.allocator);

    auto cleanup = [&]() noexcept {
        impl->~UiChatLogImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiChatLogImpl), alignof(UiChatLogImpl));
    };

    if (!impl->ring.Reserve(config.maxMessages) || !impl->filteredRing.Reserve(config.maxMessages)) {
        cleanup();
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "chat ring allocation failed", 6));
    }
    for (uint32_t i = 0u; i < config.maxMessages; ++i) {
        (void)impl->ring.TryPushBack(UiChatMessage{});
        (void)impl->filteredRing.TryPushBack(0u);
    }

    if (config.maxInputHistory > 0u) {
        if (!impl->historyRing.Reserve(config.maxInputHistory)) {
            cleanup();
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "chat history ring OOM", 7));
        }
        for (uint32_t i = 0u; i < config.maxInputHistory; ++i) {
            (void)impl->historyRing.TryPushBack(UiFixedText<256>{});
        }
    }

    UiVirtualListConfig vCfg{};
    vCfg.allocator = config.allocator;
    vCfg.viewportHeightPx = config.viewportHeightPx;
    vCfg.itemStridePx = config.rowStridePx;
    vCfg.overscanRows = config.overscanRows;
    vCfg.maxPoolRows = config.maxPoolRows;
    vCfg.totalItemCount = 0u;
    Result<void> vRes = impl->virtualList.Initialize(vCfg);
    if (vRes.IsErr()) {
        cleanup();
        return vRes;
    }
    impl->virtualList.SetItemProvider(&UiChatLogImpl::ProvideChatVirtualItem, impl);

    impl->initialized = true;
    impl->maxMessages = config.maxMessages;
    impl->maxInputHistory = config.maxInputHistory;
    impl->bottomStickyEpsilonPx = config.bottomStickyEpsilonPx;
    impl->channelFilterMask = config.initialChannelMask;
    impl->pinnedToBottom = true;
    impl->unreadCount = 0u;
    impl->historyCursor = -1;
    m_impl = impl;
    return Result<void>::Success();
}

void UiChatLogController::Shutdown() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    UiChatLogImpl* impl = m_impl;
    m_impl = nullptr;
    const AllocatorContext alloc = impl->allocator;
    impl->~UiChatLogImpl();
    alloc.DeallocateRaw(impl, sizeof(UiChatLogImpl), alignof(UiChatLogImpl));
}

bool UiChatLogController::IsInitialized() const noexcept { return m_impl != nullptr && m_impl->initialized; }

Result<void> UiChatLogController::BindToDataModel(UiSystem* uiSystem, UiContextHandle context,
                                                  StringView modelName) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    UiVirtualListModelBindingConfig cfg{};
    cfg.uiSystem = uiSystem;
    cfg.context = context;
    cfg.modelName = modelName;
    cfg.itemProvider = &UiChatLogImpl::ProvideChatVirtualItem;
    cfg.itemProviderUserData = m_impl;
    return m_impl->virtualList.BindToDataModel(cfg);
}

void UiChatLogController::UnbindDataModel() noexcept {
    if (IsInitialized()) {
        m_impl->virtualList.UnbindDataModel();
    }
}

bool UiChatLogController::IsBoundToDataModel() const noexcept {
    return IsInitialized() && m_impl->virtualList.IsBoundToDataModel();
}

Result<uint32_t> UiChatLogController::SyncDataModel() noexcept {
    if (!IsInitialized()) {
        return Result<uint32_t>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    return m_impl->virtualList.SyncDataModel();
}

Result<uint64_t> UiChatLogController::PushMessage(uint32_t channelBit, StringView sender, StringView rawText,
                                                  uint64_t timestampMs) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    if (channelBit == 0u) {
        return Result<uint64_t>::Failure(MakeUiError(ErrorCode::InvalidArgument, "channelBit must be non-zero", 2));
    }
    if (!ValidFieldText(sender) || !ValidFieldText(rawText)) {
        return Result<uint64_t>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid UTF-8 chat text", 3));
    }

    bool evictedFromFiltered = false;
    uint32_t writeSlot = 0u;
    if (m_impl->ringCount == m_impl->maxMessages) {
        writeSlot = m_impl->ringHead;
        if (m_impl->filteredCount > 0u && m_impl->filteredRing.Data()[m_impl->filteredHead] == writeSlot) {
            m_impl->filteredHead = (m_impl->filteredHead + 1u) % m_impl->maxMessages;
            --m_impl->filteredCount;
            evictedFromFiltered = true;
        }
        m_impl->ringHead = (m_impl->ringHead + 1u) % m_impl->maxMessages;
        ++m_impl->evictedCount;
    } else {
        writeSlot = (m_impl->ringHead + m_impl->ringCount) % m_impl->maxMessages;
        ++m_impl->ringCount;
    }

    const uint64_t assignedId = m_impl->nextMessageId++;
    UiChatMessage& dst = m_impl->ring.Data()[writeSlot];
    dst.messageId = assignedId;
    dst.timestampMs = timestampMs;
    dst.channelBit = channelBit;
    dst.sender.Assign(sender);
    dst.rawText.Assign(rawText);
    ++m_impl->totalPushed;

    const bool matchesFilter = (channelBit & m_impl->channelFilterMask) != 0u;
    if (matchesFilter) {
        const uint32_t insertPos = (m_impl->filteredHead + m_impl->filteredCount) % m_impl->maxMessages;
        m_impl->filteredRing.Data()[insertPos] = writeSlot;
        ++m_impl->filteredCount;
    }

    if (evictedFromFiltered) {
        const UiVirtualListRange rgBefore = m_impl->virtualList.GetRange();
        Result<void> remRes = m_impl->virtualList.NotifyItemsRemoved(0u, 1u);
        if (remRes.IsErr()) {
            return Result<uint64_t>::Failure(remRes.GetError());
        }
        if (!m_impl->pinnedToBottom) {
            const float shifted = rgBefore.scrollOffsetPx > rgBefore.itemStridePx
                                      ? (rgBefore.scrollOffsetPx - rgBefore.itemStridePx)
                                      : 0.0f;
            Result<void> scRes = m_impl->virtualList.SetScrollOffset(shifted);
            if (scRes.IsErr()) {
                return Result<uint64_t>::Failure(scRes.GetError());
            }
        }
    }

    if (matchesFilter) {
        const uint32_t prevVirtualCount = m_impl->virtualList.GetRange().totalItemCount;
        Result<void> insRes = m_impl->virtualList.NotifyItemsInserted(prevVirtualCount, 1u);
        if (insRes.IsErr()) {
            return Result<uint64_t>::Failure(insRes.GetError());
        }
        if (m_impl->pinnedToBottom) {
            const float bottomOff = m_impl->virtualList.GetRange().maxScrollOffsetPx;
            Result<void> scRes = m_impl->virtualList.SetScrollOffset(bottomOff);
            if (scRes.IsErr()) {
                return Result<uint64_t>::Failure(scRes.GetError());
            }
            m_impl->unreadCount = 0u;
        } else {
            ++m_impl->unreadCount;
        }
    }

    return Result<uint64_t>::Success(assignedId);
}

void UiChatLogController::ClearMessages() noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->ringHead = 0u;
    m_impl->ringCount = 0u;
    m_impl->filteredHead = 0u;
    m_impl->filteredCount = 0u;
    m_impl->unreadCount = 0u;
    m_impl->pinnedToBottom = true;
    (void)m_impl->virtualList.SetTotalItemCount(0u);
    m_impl->virtualList.InvalidateAllItems();
}

Result<void> UiChatLogController::SetChannelFilterMask(uint32_t channelMask) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    if (m_impl->channelFilterMask == channelMask) {
        return Result<void>::Success();
    }
    m_impl->channelFilterMask = channelMask;
    m_impl->RebuildFilteredRing();
    Result<void> cntRes = m_impl->virtualList.SetTotalItemCount(m_impl->filteredCount);
    if (cntRes.IsErr()) {
        return cntRes;
    }
    m_impl->virtualList.InvalidateAllItems();
    if (m_impl->pinnedToBottom) {
        const float bottomOff = m_impl->virtualList.GetRange().maxScrollOffsetPx;
        Result<void> scRes = m_impl->virtualList.SetScrollOffset(bottomOff);
        if (scRes.IsErr()) {
            return scRes;
        }
        m_impl->unreadCount = 0u;
    } else {
        m_impl->RefreshPinStateFromScroll();
    }
    return Result<void>::Success();
}

uint32_t UiChatLogController::GetChannelFilterMask() const noexcept {
    return IsInitialized() ? m_impl->channelFilterMask : 0u;
}

Result<void> UiChatLogController::SetScrollOffset(float scrollOffsetPx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    Result<void> r = m_impl->virtualList.SetScrollOffset(scrollOffsetPx);
    if (r.IsErr()) {
        return r;
    }
    m_impl->RefreshPinStateFromScroll();
    return Result<void>::Success();
}

Result<void> UiChatLogController::ScrollBy(float deltaPx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    Result<void> r = m_impl->virtualList.ScrollBy(deltaPx);
    if (r.IsErr()) {
        return r;
    }
    m_impl->RefreshPinStateFromScroll();
    return Result<void>::Success();
}

Result<void> UiChatLogController::ScrollToBottom() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    const float bottomOff = m_impl->virtualList.GetRange().maxScrollOffsetPx;
    Result<void> r = m_impl->virtualList.SetScrollOffset(bottomOff);
    if (r.IsErr()) {
        return r;
    }
    m_impl->pinnedToBottom = true;
    m_impl->unreadCount = 0u;
    return Result<void>::Success();
}

Result<void> UiChatLogController::SetViewportHeight(float viewportHeightPx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    Result<void> r = m_impl->virtualList.SetViewportHeight(viewportHeightPx);
    if (r.IsErr()) {
        return r;
    }
    if (m_impl->pinnedToBottom) {
        return ScrollToBottom();
    }
    m_impl->RefreshPinStateFromScroll();
    return Result<void>::Success();
}

Result<void> UiChatLogController::SetRowStride(float rowStridePx) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    Result<void> r = m_impl->virtualList.SetItemStride(rowStridePx);
    if (r.IsErr()) {
        return r;
    }
    if (m_impl->pinnedToBottom) {
        return ScrollToBottom();
    }
    m_impl->RefreshPinStateFromScroll();
    return Result<void>::Success();
}

void UiChatLogController::MarkAllRead() noexcept {
    if (IsInitialized()) {
        m_impl->unreadCount = 0u;
    }
}

bool UiChatLogController::IsPinnedToBottom() const noexcept { return IsInitialized() && m_impl->pinnedToBottom; }

uint32_t UiChatLogController::GetUnreadCount() const noexcept { return IsInitialized() ? m_impl->unreadCount : 0u; }

uint32_t UiChatLogController::GetStoredMessageCount() const noexcept {
    return IsInitialized() ? m_impl->ringCount : 0u;
}

uint32_t UiChatLogController::GetFilteredMessageCount() const noexcept {
    return IsInitialized() ? m_impl->filteredCount : 0u;
}

const UiChatMessage* UiChatLogController::GetFilteredMessage(uint32_t filteredIndex) const noexcept {
    return IsInitialized() ? m_impl->GetFilteredMessageAt(filteredIndex) : nullptr;
}

const UiChatMessage* UiChatLogController::FindMessageById(uint64_t messageId) const noexcept {
    if (!IsInitialized() || messageId == 0u || m_impl->ringCount == 0u) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < m_impl->ringCount; ++i) {
        const uint32_t slot = (m_impl->ringHead + i) % m_impl->maxMessages;
        if (m_impl->ring.Data()[slot].messageId == messageId) {
            return &m_impl->ring.Data()[slot];
        }
    }
    return nullptr;
}

UiVirtualListRange UiChatLogController::GetVirtualListRange() const noexcept {
    return IsInitialized() ? m_impl->virtualList.GetRange() : UiVirtualListRange{};
}

Span<const UiVirtualListRowBinding> UiChatLogController::GetPoolBindings() const noexcept {
    return IsInitialized() ? m_impl->virtualList.GetPoolBindings() : Span<const UiVirtualListRowBinding>{};
}

const UiVirtualizedListController* UiChatLogController::GetVirtualList() const noexcept {
    return IsInitialized() ? &m_impl->virtualList : nullptr;
}

UiChatLogStats UiChatLogController::GetStats() const noexcept {
    if (!IsInitialized()) {
        return UiChatLogStats{};
    }
    UiChatLogStats st{};
    st.totalPushed = m_impl->totalPushed;
    st.evictedCount = m_impl->evictedCount;
    st.storedMessageCount = m_impl->ringCount;
    st.filteredMessageCount = m_impl->filteredCount;
    st.unreadCount = m_impl->unreadCount;
    st.channelFilterMask = m_impl->channelFilterMask;
    st.inputHistoryCount = m_impl->historyCount;
    st.inputHistoryCursor = m_impl->historyCursor;
    st.pinnedToBottom = m_impl->pinnedToBottom;
    return st;
}

Result<void> UiChatLogController::PushInputHistory(StringView utf8Text) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "chat log not initialized", 1));
    }
    if (!ValidFieldText(utf8Text)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid UTF-8 input history text", 2));
    }
    m_impl->historyCursor = -1;
    m_impl->savedDraft.Clear();
    if (utf8Text.IsEmpty() || m_impl->maxInputHistory == 0u) {
        return Result<void>::Success();
    }
    uint32_t writeSlot = 0u;
    if (m_impl->historyCount == m_impl->maxInputHistory) {
        writeSlot = m_impl->historyHead;
        m_impl->historyHead = (m_impl->historyHead + 1u) % m_impl->maxInputHistory;
    } else {
        writeSlot = (m_impl->historyHead + m_impl->historyCount) % m_impl->maxInputHistory;
        ++m_impl->historyCount;
    }
    m_impl->historyRing.Data()[writeSlot].Assign(utf8Text);
    return Result<void>::Success();
}

bool UiChatLogController::RecallPrevHistory(StringView currentInput, UiFixedText<256>& outText) noexcept {
    if (!IsInitialized() || m_impl->historyCount == 0u) {
        return false;
    }
    if (m_impl->historyCursor < 0) {
        m_impl->savedDraft.Assign(currentInput);
        m_impl->historyCursor = 0;
        outText = m_impl->GetHistoryFromNewest(0u);
        return true;
    }
    const uint32_t nextIdx = static_cast<uint32_t>(m_impl->historyCursor) + 1u;
    if (nextIdx >= m_impl->historyCount) {
        outText = m_impl->GetHistoryFromNewest(static_cast<uint32_t>(m_impl->historyCursor));
        return false;
    }
    m_impl->historyCursor = static_cast<int32_t>(nextIdx);
    outText = m_impl->GetHistoryFromNewest(nextIdx);
    return true;
}

bool UiChatLogController::RecallNextHistory(UiFixedText<256>& outText) noexcept {
    if (!IsInitialized() || m_impl->historyCursor < 0) {
        return false;
    }
    if (m_impl->historyCursor > 0) {
        --m_impl->historyCursor;
        outText = m_impl->GetHistoryFromNewest(static_cast<uint32_t>(m_impl->historyCursor));
        return true;
    }
    m_impl->historyCursor = -1;
    outText = m_impl->savedDraft;
    return true;
}

void UiChatLogController::ResetInputHistoryCursor() noexcept {
    if (IsInitialized()) {
        m_impl->historyCursor = -1;
        m_impl->savedDraft.Clear();
    }
}

void UiChatLogController::ClearInputHistory() noexcept {
    if (IsInitialized()) {
        m_impl->historyHead = 0u;
        m_impl->historyCount = 0u;
        m_impl->historyCursor = -1;
        m_impl->savedDraft.Clear();
    }
}

uint32_t UiChatLogController::GetInputHistoryCount() const noexcept {
    return IsInitialized() ? m_impl->historyCount : 0u;
}

int32_t UiChatLogController::GetInputHistoryCursor() const noexcept {
    return IsInitialized() ? m_impl->historyCursor : -1;
}

StringView UiChatLogController::GetSavedDraft() const noexcept {
    return IsInitialized() ? m_impl->savedDraft.View() : StringView();
}

} // namespace nova::ui
