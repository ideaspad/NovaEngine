#include "presentation_rmlui_element.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

namespace nova::ui_presentation {

namespace detail {

namespace {

ActiveRmlRenderScope g_activeScope{};
RmlUiNovaViewRenderTrace g_trace{};
bool g_instancerRegistered = false;

class NovaViewInstancer final : public Rml::ElementInstancer {
public:
    Rml::ElementPtr InstanceElement(Rml::Element* /*parent*/, const Rml::String& tag,
                                    const Rml::XMLAttributes& /*attributes*/) override {
        return Rml::ElementPtr(new NovaViewElement(tag));
    }

    void ReleaseElement(Rml::Element* element) override { delete element; }
};

NovaViewInstancer g_novaViewInstancer{};

[[nodiscard]] Transform2D ExtractAffine2DFromMatrix4(const Rml::Matrix4f& mat) noexcept {
    // Rml::Matrix4f is column-major (operator[](col)[row]) in RmlUi 6.1.
    // Extract 2D affine rows 0 & 1 (columns 0, 1, and translation column 3).
    const float m00 = mat[0][0];
    const float m01 = mat[1][0];
    const float m02 = mat[3][0];
    const float m10 = mat[0][1];
    const float m11 = mat[1][1];
    const float m12 = mat[3][1];
    if (!IsFiniteFloat(m00) || !IsFiniteFloat(m01) || !IsFiniteFloat(m02) || !IsFiniteFloat(m10) ||
        !IsFiniteFloat(m11) || !IsFiniteFloat(m12)) {
        return Transform2D::Identity();
    }
    return Transform2D(m00, m01, m02, m10, m11, m12);
}

} // namespace

NovaViewElement::NovaViewElement(const Rml::String& tag) noexcept : Rml::Element(tag) {}

void NovaViewElement::OnAttributeChange(const Rml::ElementAttributes& changedAttributes) {
    Rml::Element::OnAttributeChange(changedAttributes);
    if (changedAttributes.find("view-key") != changedAttributes.end()) {
        const Rml::String key = GetAttribute<Rml::String>("view-key", "");
        m_viewKey.Assign(StringView(key.c_str(), key.size()));
        m_cachedSlotIndex = UINT32_MAX;
        m_cachedDocumentSlot = 0u;
        m_cachedDocumentGeneration = 0u;
        m_cachedBindingGeneration = 0u;
        m_cachedWorldKey = 0u;
    }
}

void NovaViewElement::OnRender() {
    ++g_trace.onRenderCallbacks;
    if (g_activeScope.bridge == nullptr) {
        return;
    }

    // Resolve the DocumentTableIdentity scoped to this element's owner window document (TD-030).
    DocumentTableIdentity resolvedDocId{};
    if (g_activeScope.bindingCount > 0u) {
        StringView ownerWindowId{};
        Rml::String ownerWinAttr{};
        if (Rml::ElementDocument* ownerDoc = GetOwnerDocument(); ownerDoc != nullptr) {
            ownerWinAttr = ownerDoc->GetAttribute<Rml::String>("__nova_window_id", "");
            ownerWindowId = StringView(ownerWinAttr.c_str(), ownerWinAttr.size());
        }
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

    if (m_viewKey.IsEmpty()) {
        const Rml::String key = GetAttribute<Rml::String>("view-key", "");
        m_viewKey.Assign(StringView(key.c_str(), key.size()));
    }
    if (m_viewKey.IsEmpty()) {
        return;
    }

    // Resolve view-key to bounded slot index once per (session, world, docSlot, docGen, bindingGen).
    if (m_cachedSlotIndex == UINT32_MAX || m_cachedSessionId != resolvedDocId.sessionId ||
        m_cachedWorldKey != resolvedDocId.worldKey || m_cachedDocumentSlot != resolvedDocId.documentSlot ||
        m_cachedDocumentGeneration != resolvedDocId.documentGeneration ||
        m_cachedBindingGeneration != resolvedDocId.bindingGeneration) {
        const Result<uint32_t> lookupRes =
            g_activeScope.bridge->LookupSlotIndexByKey(resolvedDocId, m_viewKey.View());
        if (lookupRes.IsErr()) {
            return;
        }
        m_cachedSlotIndex = lookupRes.Value();
        m_cachedSessionId = resolvedDocId.sessionId;
        m_cachedWorldKey = resolvedDocId.worldKey;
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
    geom.contentOriginPhysical = Vec2(absOrigin.x, absOrigin.y);
    geom.contentSizePhysical = Vec2(boxSize.x, boxSize.y);
    geom.dpr = g_activeScope.dpr > 0.0f ? g_activeScope.dpr : 1.0f;
    geom.rmlEffectiveOpacity = computedOpacity;
    geom.visible = IsVisible(true);
    geom.ancestorTransform = Transform2D::Identity();
    geom.ancestorClipCount = 0u;

    // Copy active scissor clip & transform directly from RmlUi's RenderManager (rmlui.md §6).
    if (Rml::RenderManager* rm = GetRenderManager(); rm != nullptr) {
        const Rml::RenderState& rs = rm->GetState();
        geom.ancestorTransform = ExtractAffine2DFromMatrix4(rs.transform);
        if (rs.scissor_region.Valid()) {
            PixelRectI scissor{};
            scissor.left = rs.scissor_region.Left();
            scissor.top = rs.scissor_region.Top();
            scissor.right = rs.scissor_region.Right();
            scissor.bottom = rs.scissor_region.Bottom();
            geom.ancestorClips[geom.ancestorClipCount++] = scissor;
        }
    }

    const uint64_t g2dItemsBefore =
        (g_activeScope.graphics2D != nullptr && g_activeScope.graphics2D->IsInitialized())
            ? static_cast<uint64_t>(g_activeScope.graphics2D->Items().Size())
            : 0u;

    const Result<void> renderRes =
        g_activeScope.bridge->RenderSlotInPlace(resolvedDocId, geom, g_activeScope.graphics2D);
    (void)renderRes;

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
    // Rml::Factory::RegisterElementInstancer is idempotent for the same tag & static instancer.
    Rml::Factory::RegisterElementInstancer("nova-view", &detail::g_novaViewInstancer);
    detail::g_instancerRegistered = true;
    return Result<void>::Success();
}

void UnregisterNovaViewRmlUiElementScope() noexcept {
    detail::g_activeScope = detail::ActiveRmlRenderScope{};
}

RmlUiNovaViewRenderTrace GetLastNovaViewRenderTrace() noexcept { return detail::g_trace; }

void ResetNovaViewRenderTrace() noexcept { detail::g_trace = RmlUiNovaViewRenderTrace{}; }

ScopedRmlUiPresentationRenderFrame::ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge,
                                                                       const DocumentTableIdentity& identity,
                                                                       render::Graphics2D* graphics2D,
                                                                       float dpr) noexcept
    : m_active(true) {
    detail::g_activeScope = detail::ActiveRmlRenderScope{};
    detail::g_activeScope.bridge = bridge;
    detail::g_activeScope.identity = identity;
    detail::g_activeScope.graphics2D = graphics2D;
    detail::g_activeScope.dpr = dpr > 0.0f ? dpr : 1.0f;
}

ScopedRmlUiPresentationRenderFrame::ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge,
                                                                       Span<const WindowDocumentBinding> bindings,
                                                                       render::Graphics2D* graphics2D,
                                                                       float dpr) noexcept
    : m_active(true) {
    detail::g_activeScope = detail::ActiveRmlRenderScope{};
    detail::g_activeScope.bridge = bridge;
    const size_t n = bindings.Size() < kMaxDocuments ? bindings.Size() : kMaxDocuments;
    for (size_t i = 0u; i < n; ++i) {
        detail::g_activeScope.bindings[i] = bindings[i];
    }
    detail::g_activeScope.bindingCount = static_cast<uint32_t>(n);
    detail::g_activeScope.graphics2D = graphics2D;
    detail::g_activeScope.dpr = dpr > 0.0f ? dpr : 1.0f;
}

ScopedRmlUiPresentationRenderFrame::~ScopedRmlUiPresentationRenderFrame() noexcept {
    if (m_active) {
        detail::g_activeScope = detail::ActiveRmlRenderScope{};
        m_active = false;
    }
}

} // namespace nova::ui_presentation
