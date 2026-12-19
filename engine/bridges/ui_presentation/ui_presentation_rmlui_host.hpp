#pragma once

// NovaEngine P20: Public zero-RmlUi host interface for registering the <nova-view>
// RmlUi leaf element and binding an active UiPresentationBridge during UiSystem::RenderContext.
// Strictly exposes ZERO RmlUi headers/types and ZERO STL containers (ADR-0012).

#include <stdint.h>

#include "graphics2d.hpp"
#include "sequence/error.hpp"
#include "ui_presentation_bridge.hpp"

namespace nova::ui_presentation {

// Registers the private <nova-view> custom leaf element instancer with RmlUi's Factory.
// Call after UiSystem::Initialize() and before loading documents containing <nova-view>.
[[nodiscard]] Result<void> RegisterNovaViewRmlUiElement() noexcept;

// Clears active element callback state (safe to call before UiSystem::Shutdown()).
void UnregisterNovaViewRmlUiElementScope() noexcept;

// Stats observed from live RmlUi <nova-view> elements during the last scoped render pass.
struct RmlUiNovaViewRenderTrace {
    uint32_t onRenderCallbacks = 0u;
    uint32_t resolvedSlotLookups = 0u;
    uint32_t cachedSlotHits = 0u;
    uint32_t pointerEventsMismatchCount = 0u;
    uint32_t clippedEmptyCount = 0u;
    FixedArray<ui::UiFixedText<64>, kMaxSlotsPerDocument> renderedViewKeys{};
    FixedArray<uint64_t, kMaxSlotsPerDocument> renderedGraphics2DItemCountBefore{};
    FixedArray<uint64_t, kMaxSlotsPerDocument> renderedGraphics2DItemCountAfter{};
    uint32_t renderedKeyCount = 0u;
};

[[nodiscard]] RmlUiNovaViewRenderTrace GetLastNovaViewRenderTrace() noexcept;
void ResetNovaViewRenderTrace() noexcept;

// Per-window binding associating an RmlUi windowId with a mounted DocumentTableIdentity.
// An empty windowId acts as a fallback ONLY for windows without an explicit binding.
struct WindowDocumentBinding {
    StringView windowId{};
    DocumentTableIdentity identity{};
};

// RAII scope that installs the active UiPresentationBridge & document table identity
// around UiSystem::RenderContext(ctx, graphics2D), matching rmlui.md §4.
class ScopedRmlUiPresentationRenderFrame {
public:
    ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge, const DocumentTableIdentity& identity,
                                       render::Graphics2D* graphics2D, float dpr = 1.0f) noexcept;
    ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge, Span<const WindowDocumentBinding> bindings,
                                       render::Graphics2D* graphics2D, float dpr = 1.0f) noexcept;
    ~ScopedRmlUiPresentationRenderFrame() noexcept;

    ScopedRmlUiPresentationRenderFrame(const ScopedRmlUiPresentationRenderFrame&) = delete;
    ScopedRmlUiPresentationRenderFrame& operator=(const ScopedRmlUiPresentationRenderFrame&) = delete;

private:
    bool m_active = false;
};

} // namespace nova::ui_presentation
