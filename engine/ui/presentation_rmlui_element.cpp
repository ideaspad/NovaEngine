#include "presentation_rmlui_element.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

namespace nova::ui_presentation {

namespace detail {

namespace {

inline constexpr uint32_t kMaxRenderScopeDepth = kMaxPresentationRenderScopeDepth;

struct RenderScopeEntry {
    ActiveRmlRenderScope scope{};
    const ScopedRmlUiPresentationRenderFrame* owner = nullptr;
    uint64_t token = 0u;
    uint64_t epoch = 0u;
};

ActiveRmlRenderScope g_activeScope{};
uint64_t g_activeScopeToken = 0u;
uint64_t g_activeScopeEpoch = 0u;
FixedArray<RenderScopeEntry, kMaxRenderScopeDepth> g_scopeStack{};
uint32_t g_scopeDepth = 0u;
uint64_t g_nextScopeToken = 1u;
uint64_t g_scopeEpoch = 1u;
RmlUiNovaViewRenderTrace g_trace{};
bool g_instancerRegistered = false;

[[nodiscard]] inline float SanitizeDpr(float dpr) noexcept {
    return (IsFiniteFloat(dpr) && dpr > 0.0f) ? dpr : 1.0f;
}

[[nodiscard]] inline uint64_t AllocateScopeToken() noexcept {
    const uint64_t token = g_nextScopeToken;
    g_nextScopeToken = (g_nextScopeToken == UINT64_MAX) ? 1u : (g_nextScopeToken + 1u);
    return token;
}

inline void BumpScopeEpoch() noexcept {
    g_scopeEpoch = (g_scopeEpoch == UINT64_MAX) ? 1u : (g_scopeEpoch + 1u);
}

inline void SyncActiveScopeFromStack() noexcept {
    if (g_scopeDepth == 0u) {
        g_activeScope = ActiveRmlRenderScope{};
        g_activeScopeToken = 0u;
        g_activeScopeEpoch = 0u;
        return;
    }
    const RenderScopeEntry& top = g_scopeStack[g_scopeDepth - 1u];
    g_activeScope = top.scope;
    g_activeScopeToken = top.token;
    g_activeScopeEpoch = top.epoch;
}

[[nodiscard]] inline bool PushRenderScope(const ScopedRmlUiPresentationRenderFrame* owner,
                                          const ActiveRmlRenderScope& nextScope) noexcept {
    if (owner == nullptr || nextScope.bridge == nullptr || nextScope.bindingCount > kMaxDocuments ||
        g_scopeDepth >= kMaxRenderScopeDepth) {
        return false;
    }
    for (uint32_t i = 0u; i < g_scopeDepth; ++i) {
        if (g_scopeStack[i].owner == owner) {
            return false;
        }
    }
    RenderScopeEntry entry{};
    entry.scope = nextScope;
    entry.owner = owner;
    entry.token = AllocateScopeToken();
    entry.epoch = g_scopeEpoch;
    g_scopeStack[g_scopeDepth++] = entry;
    SyncActiveScopeFromStack();
    return true;
}

inline void PopRenderScope(const ScopedRmlUiPresentationRenderFrame* owner) noexcept {
    if (owner == nullptr || g_scopeDepth == 0u) {
        return;
    }
    // Search top-down so LIFO pops hit immediately at g_scopeDepth - 1.
    // Invalidated scopes (cleared by UnregisterNovaViewRmlUiElementScope epoch bump) are absent
    // and become safe no-ops; out-of-order destruction removes only the matching entry without
    // popping a newer top scope or resurrecting an already-destroyed outer scope.
    for (uint32_t i = g_scopeDepth; i > 0u; --i) {
        const uint32_t idx = i - 1u;
        if (g_scopeStack[idx].owner == owner && g_scopeStack[idx].epoch == g_scopeEpoch) {
            for (uint32_t j = idx + 1u; j < g_scopeDepth; ++j) {
                g_scopeStack[j - 1u] = g_scopeStack[j];
            }
            --g_scopeDepth;
            g_scopeStack[g_scopeDepth] = RenderScopeEntry{};
            SyncActiveScopeFromStack();
            return;
        }
    }
}

class NovaViewInstancer final : public Rml::ElementInstancer {
public:
    Rml::ElementPtr InstanceElement(Rml::Element* /*parent*/, const Rml::String& tag,
                                    const Rml::XMLAttributes& /*attributes*/) override {
        return Rml::ElementPtr(new NovaViewElement(tag));
    }

    void ReleaseElement(Rml::Element* element) override { delete element; }
};

NovaViewInstancer g_novaViewInstancer{};

[[nodiscard]] bool TryExtractAffine2DFromMatrix4(const Rml::Matrix4f& mat, Transform2D& out) noexcept {
    // Rml::Matrix4f is column-major (operator[](col)[row]) in RmlUi 6.1.
    // Extract 2D affine rows 0 & 1 (columns 0, 1, and translation column 3).
    // Reject non-finite, perspective/projective, or singular transforms (rmlui.md §6).
    const float m00 = mat[0][0];
    const float m01 = mat[1][0];
    const float m02 = mat[3][0];
    const float m10 = mat[0][1];
    const float m11 = mat[1][1];
    const float m12 = mat[3][1];
    const float p0 = mat[0][3];
    const float p1 = mat[1][3];
    const float p3 = mat[3][3];
    if (!IsFiniteFloat(m00) || !IsFiniteFloat(m01) || !IsFiniteFloat(m02) || !IsFiniteFloat(m10) ||
        !IsFiniteFloat(m11) || !IsFiniteFloat(m12) || !IsFiniteFloat(p0) || !IsFiniteFloat(p1) ||
        !IsFiniteFloat(p3)) {
        return false;
    }
    constexpr float kProjEps = 1e-5f;
    if (AbsFloat(p0) > kProjEps || AbsFloat(p1) > kProjEps || AbsFloat(p3 - 1.0f) > kProjEps) {
        return false;
    }
    const Transform2D candidate(m00, m01, m02, m10, m11, m12);
    Transform2D inv = Transform2D::Identity();
    if (!candidate.TryInverse(inv)) {
        return false;
    }
    out = candidate;
    return true;
}

} // namespace

NovaViewElement::NovaViewElement(const Rml::String& tag) noexcept : Rml::Element(tag) {}

NovaViewElement::~NovaViewElement() { InvalidateSlotCache(); }

void NovaViewElement::InvalidateSlotCache() noexcept {
    m_cachedBridge = nullptr;
    m_cachedOwnerDocument = nullptr;
    m_cachedSlotIndex = UINT32_MAX;
    m_cachedContextSlot = 0u;
    m_cachedContextGeneration = 0u;
    m_cachedDocumentSlot = 0u;
    m_cachedDocumentGeneration = 0u;
    m_cachedBindingGeneration = 0u;
    m_cachedSessionId = 0u;
    m_cachedWorldKey = 0u;
}

void NovaViewElement::OnAttributeChange(const Rml::ElementAttributes& changedAttributes) {
    Rml::Element::OnAttributeChange(changedAttributes);
    if (changedAttributes.find("view-key") != changedAttributes.end()) {
        const Rml::String key = GetAttribute<Rml::String>("view-key", "");
        if (key.size() >= sizeof(m_viewKey.data)) {
            m_viewKey.Clear();
            m_viewKeyOverflow = true;
        } else {
            m_viewKeyOverflow = false;
            m_viewKey.Assign(StringView(key.c_str(), key.size()));
        }
        InvalidateSlotCache();
    }
}

void NovaViewElement::OnChildAdd(Rml::Element* child) {
    Rml::Element::OnChildAdd(child);
    if (child == this) {
        InvalidateSlotCache();
    }
}

void NovaViewElement::OnChildRemove(Rml::Element* child) {
    Rml::Element::OnChildRemove(child);
    if (child == this) {
        InvalidateSlotCache();
    }
}

void NovaViewElement::OnRender() {
    ++g_trace.onRenderCallbacks;
    const uint64_t entryScopeToken = g_activeScopeToken;
    const uint64_t entryScopeEpoch = g_activeScopeEpoch;
    UiPresentationBridge* const entryBridge = g_activeScope.bridge;
    if (entryBridge == nullptr || entryScopeToken == 0u || entryScopeEpoch == 0u ||
        entryScopeEpoch != g_scopeEpoch) {
        return;
    }

    Rml::ElementDocument* const ownerDoc = GetOwnerDocument();
    if (ownerDoc == nullptr) {
        InvalidateSlotCache();
        return;
    }

    // Resolve the DocumentTableIdentity scoped to this element's owner window document (TD-030).
    DocumentTableIdentity resolvedDocId{};
    if (g_activeScope.bindingCount > 0u) {
        const Rml::String ownerWinAttr = ownerDoc->GetAttribute<Rml::String>("__nova_window_id", "");
        const StringView ownerWindowId(ownerWinAttr.c_str(), ownerWinAttr.size());
        bool matchedExplicit = false;
        if (!ownerWindowId.IsEmpty()) {
            for (uint32_t bi = 0u; bi < g_activeScope.bindingCount; ++bi) {
                const WindowDocumentBinding& b = g_activeScope.bindings[bi];
                if (!b.windowId.IsEmpty() && b.windowId == ownerWindowId && b.identity.IsValid()) {
                    resolvedDocId = b.identity;
                    matchedExplicit = true;
                    break;
                }
            }
        }
        if (!matchedExplicit) {
            // Fallback ONLY to an unbound (empty windowId) entry for legacy single-doc mounts.
            for (uint32_t bi = 0u; bi < g_activeScope.bindingCount; ++bi) {
                const WindowDocumentBinding& b = g_activeScope.bindings[bi];
                if (b.windowId.IsEmpty() && b.identity.IsValid()) {
                    resolvedDocId = b.identity;
                    break;
                }
            }
        }
    } else if (g_activeScope.identity.IsValid()) {
        resolvedDocId = g_activeScope.identity;
    }

    if (!resolvedDocId.IsValid()) {
        return;
    }

    if (m_viewKeyOverflow) {
        return;
    }
    if (m_viewKey.IsEmpty()) {
        const Rml::String key = GetAttribute<Rml::String>("view-key", "");
        if (key.size() >= sizeof(m_viewKey.data)) {
            m_viewKey.Clear();
            m_viewKeyOverflow = true;
            return;
        }
        m_viewKey.Assign(StringView(key.c_str(), key.size()));
    }
    if (m_viewKey.IsEmpty()) {
        return;
    }

    // Resolve view-key to bounded slot index once per (bridge, ownerDoc, session, world, ctxSlot, ctxGen, docSlot, docGen, bindingGen).
    if (m_cachedSlotIndex == UINT32_MAX || m_cachedBridge != g_activeScope.bridge ||
        m_cachedOwnerDocument != ownerDoc || m_cachedSessionId != resolvedDocId.sessionId ||
        m_cachedWorldKey != resolvedDocId.worldKey || m_cachedContextSlot != resolvedDocId.contextSlot ||
        m_cachedContextGeneration != resolvedDocId.contextGeneration ||
        m_cachedDocumentSlot != resolvedDocId.documentSlot ||
        m_cachedDocumentGeneration != resolvedDocId.documentGeneration ||
        m_cachedBindingGeneration != resolvedDocId.bindingGeneration) {
        const Result<uint32_t> lookupRes =
            g_activeScope.bridge->LookupSlotIndexByKey(resolvedDocId, m_viewKey.View());
        if (lookupRes.IsErr()) {
            InvalidateSlotCache();
            return;
        }
        m_cachedBridge = g_activeScope.bridge;
        m_cachedOwnerDocument = ownerDoc;
        m_cachedSlotIndex = lookupRes.Value();
        m_cachedSessionId = resolvedDocId.sessionId;
        m_cachedWorldKey = resolvedDocId.worldKey;
        m_cachedContextSlot = resolvedDocId.contextSlot;
        m_cachedContextGeneration = resolvedDocId.contextGeneration;
        m_cachedDocumentSlot = resolvedDocId.documentSlot;
        m_cachedDocumentGeneration = resolvedDocId.documentGeneration;
        m_cachedBindingGeneration = resolvedDocId.bindingGeneration;
        ++g_trace.resolvedSlotLookups;
    } else {
        ++g_trace.cachedSlotHits;
    }

    // Check pointer-events vs input-mode attribute agreement (rmlui.md §2).
    const Rml::Style::PointerEvents pe = GetComputedValues().pointer_events();
    const Rml::String inputModeAttr = GetAttribute<Rml::String>("input-mode", "none");
    if (inputModeAttr != "none" && inputModeAttr != "box" && inputModeAttr != "shape") {
        ++g_trace.pointerEventsMismatchCount;
        return;
    }
    const bool wantsAuto = (inputModeAttr == "box" || inputModeAttr == "shape");
    const bool actualAuto = (pe == Rml::Style::PointerEvents::Auto);
    if (wantsAuto != actualAuto) {
        ++g_trace.pointerEventsMismatchCount;
        return;
    }

    // Read RmlUi content origin & box size (already includes scroll offset & unit conversion; never re-subtract scroll!).
    const Rml::Vector2f absOrigin = GetAbsoluteOffset(Rml::BoxArea::Content);
    const Rml::Vector2f boxSize = GetBox().GetSize(Rml::BoxArea::Content);
    const float computedOpacity = GetComputedValues().opacity();

    SlotRenderGeometryInput geom{};
    geom.slotIndex = m_cachedSlotIndex;
    if (IsFiniteFloat(absOrigin.x) && IsFiniteFloat(absOrigin.y) && IsFiniteFloat(boxSize.x) &&
        IsFiniteFloat(boxSize.y) && boxSize.x > 0.0f && boxSize.y > 0.0f) {
        geom.contentOriginPhysical = Vec2(absOrigin.x, absOrigin.y);
        geom.contentSizePhysical = Vec2(boxSize.x, boxSize.y);
    } else {
        geom.contentOriginPhysical = Vec2(0.0f, 0.0f);
        geom.contentSizePhysical = Vec2(0.0f, 0.0f);
    }
    geom.dpr = SanitizeDpr(g_activeScope.dpr);
    geom.rmlEffectiveOpacity = Clamp01(computedOpacity);
    geom.visible = IsVisible(true);
    geom.ancestorTransform = Transform2D::Identity();
    geom.ancestorClipCount = 0u;

    // Copy active scissor clip & transform directly from RmlUi's RenderManager (rmlui.md §6),
    // and clamp to the owning Rml::Context viewport bounds [0, dims.x) x [0, dims.y).
    bool hasClip = false;
    PixelRectI effectiveViewportClip{};
    if (Rml::Context* ctx = GetContext(); ctx != nullptr) {
        const Rml::Vector2i dims = ctx->GetDimensions();
        hasClip = true;
        if (dims.x > 0 && dims.y > 0) {
            effectiveViewportClip =
                PixelRectI{0, 0, ClampPixelCoordToSafeRange(dims.x), ClampPixelCoordToSafeRange(dims.y)};
        } else {
            effectiveViewportClip = PixelRectI{};
        }
    }

    if (Rml::RenderManager* rm = GetRenderManager(); rm != nullptr) {
        const Rml::RenderState& rs = rm->GetState();
        Transform2D extracted = Transform2D::Identity();
        if (!TryExtractAffine2DFromMatrix4(rs.transform, extracted)) {
            ++g_trace.clippedEmptyCount;
            return;
        }
        geom.ancestorTransform = extracted;
        if (rs.scissor_region.Valid()) {
            const PixelRectI scissor = ClampPixelRectToSafeRange(PixelRectI{
                rs.scissor_region.Left(),
                rs.scissor_region.Top(),
                rs.scissor_region.Right(),
                rs.scissor_region.Bottom(),
            });
            effectiveViewportClip = hasClip ? IntersectPixelRects(effectiveViewportClip, scissor) : scissor;
            hasClip = true;
        }
    }

    if (hasClip && geom.ancestorClipCount < kMaxClipAncestors) {
        geom.ancestorClips[geom.ancestorClipCount++] = effectiveViewportClip;
    }

    render::Graphics2D* const entryGraphics2D = g_activeScope.graphics2D;
    const uint64_t g2dItemsBefore =
        (entryGraphics2D != nullptr && entryGraphics2D->IsInitialized())
            ? static_cast<uint64_t>(entryGraphics2D->Items().Size())
            : 0u;
    const uint32_t skippedBefore = entryBridge->Diagnostics().skippedEmptyClipSlots;

    const Result<void> renderRes =
        entryBridge->RenderSlotInPlace(resolvedDocId, geom, entryGraphics2D);

    // Re-validate active scope pointer, monotonic token, and epoch after RenderSlotInPlace():
    // a re-entrant callback may have invoked UnregisterNovaViewRmlUiElementScope() or replaced
    // the active render scope.
    if (g_activeScope.bridge == nullptr || g_activeScope.bridge != entryBridge ||
        g_activeScopeToken != entryScopeToken || g_activeScopeEpoch != entryScopeEpoch ||
        g_scopeEpoch != entryScopeEpoch) {
        InvalidateSlotCache();
        return;
    }

    const uint32_t skippedAfter = g_activeScope.bridge->Diagnostics().skippedEmptyClipSlots;
    if (skippedAfter > skippedBefore) {
        ++g_trace.clippedEmptyCount;
    }
    if (renderRes.IsErr() || skippedAfter > skippedBefore) {
        return;
    }

    const uint64_t g2dItemsAfter =
        (g_activeScope.graphics2D != nullptr && g_activeScope.graphics2D->IsInitialized())
            ? static_cast<uint64_t>(g_activeScope.graphics2D->Items().Size())
            : 0u;

    if (g_trace.renderedKeyCount < kMaxSlotsPerDocument) {
        const uint32_t idx = g_trace.renderedKeyCount++;
        g_trace.renderedViewKeys[idx] = m_viewKey;
        g_trace.renderedGraphics2DItemCountBefore[idx] = g2dItemsBefore;
        g_trace.renderedGraphics2DItemCountAfter[idx] = g2dItemsAfter;
    }
}

} // namespace detail

Result<void> RegisterNovaViewRmlUiElement() noexcept {
    if (Rml::GetSystemInterface() == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("UI.Presentation"), StringView("RmlUi not initialized"), 0u});
    }
    // Rml::Factory::RegisterElementInstancer is idempotent for the same tag & static instancer.
    Rml::Factory::RegisterElementInstancer("nova-view", &detail::g_novaViewInstancer);
    detail::g_instancerRegistered = true;
    return Result<void>::Success();
}

void UnregisterNovaViewRmlUiElementScope() noexcept {
    detail::BumpScopeEpoch();
    for (uint32_t i = 0u; i < detail::kMaxRenderScopeDepth; ++i) {
        detail::g_scopeStack[i] = detail::RenderScopeEntry{};
    }
    detail::g_scopeDepth = 0u;
    detail::SyncActiveScopeFromStack();
}

RmlUiNovaViewRenderTrace GetLastNovaViewRenderTrace() noexcept { return detail::g_trace; }

void ResetNovaViewRenderTrace() noexcept { detail::g_trace = RmlUiNovaViewRenderTrace{}; }

ScopedRmlUiPresentationRenderFrame::ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge,
                                                                       const DocumentTableIdentity& identity,
                                                                       render::Graphics2D* graphics2D,
                                                                       float dpr) noexcept
    : m_active(false) {
    if (!CanBindPresentationRenderFrame(bridge, identity)) {
        return;
    }
    detail::ActiveRmlRenderScope next{};
    next.bridge = bridge;
    next.identity = identity;
    next.graphics2D = graphics2D;
    next.dpr = detail::SanitizeDpr(dpr);
    m_active = detail::PushRenderScope(this, next);
}

ScopedRmlUiPresentationRenderFrame::ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge,
                                                                       Span<const WindowDocumentBinding> bindings,
                                                                       render::Graphics2D* graphics2D,
                                                                       float dpr) noexcept
    : m_active(false) {
    if (!CanBindPresentationRenderFrame(bridge, bindings)) {
        return;
    }
    detail::ActiveRmlRenderScope next{};
    next.bridge = bridge;
    for (size_t i = 0u; i < bindings.Size(); ++i) {
        next.bindings[i] = bindings[i];
    }
    next.bindingCount = static_cast<uint32_t>(bindings.Size());
    next.graphics2D = graphics2D;
    next.dpr = detail::SanitizeDpr(dpr);
    m_active = detail::PushRenderScope(this, next);
}

ScopedRmlUiPresentationRenderFrame::~ScopedRmlUiPresentationRenderFrame() noexcept {
    if (m_active) {
        detail::PopRenderScope(this);
        m_active = false;
    }
}

} // namespace nova::ui_presentation
