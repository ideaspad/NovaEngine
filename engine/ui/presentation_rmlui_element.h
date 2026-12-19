#pragma once

// Strictly PRIVATE RmlUi integration header for P20 <nova-view> custom leaf element.
// Intentionally named .h (NOT .hpp) so engine/ui/*.hpp remains exclusively the 4 public
// zero-RmlUi headers verified by tests/ui/verify.py (ADR-0012).

#include <RmlUi/Core.h>
#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/RenderManager.h>

#include "ui_presentation_rmlui_host.hpp"

namespace nova::ui_presentation::detail {

struct ActiveRmlRenderScope {
    UiPresentationBridge* bridge = nullptr;
    DocumentTableIdentity identity{};
    FixedArray<WindowDocumentBinding, kMaxDocuments> bindings{};
    uint32_t bindingCount = 0u;
    render::Graphics2D* graphics2D = nullptr;
    float dpr = 1.0f;
};

class NovaViewElement final : public Rml::Element {
public:
    RMLUI_RTTI_DefineWithParent(NovaViewElement, Rml::Element)

    explicit NovaViewElement(const Rml::String& tag) noexcept;
    ~NovaViewElement() override = default;

protected:
    void OnAttributeChange(const Rml::ElementAttributes& changedAttributes) override;
    void OnRender() override;

private:
    ui::UiFixedText<64> m_viewKey{};
    uint32_t m_cachedSlotIndex = UINT32_MAX;
    uint32_t m_cachedDocumentSlot = 0u;
    uint32_t m_cachedDocumentGeneration = 0u;
    uint32_t m_cachedBindingGeneration = 0u;
    uint64_t m_cachedSessionId = 0u;
    uint64_t m_cachedWorldKey = 0u;
};

} // namespace nova::ui_presentation::detail
