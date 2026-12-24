#pragma once

// NovaEngine P20: Public zero-RmlUi host interface for registering the <nova-view>
// RmlUi leaf element and binding an active UiPresentationBridge during UiSystem::RenderContext.
// Strictly exposes ZERO RmlUi headers/types and ZERO STL containers (ADR-0012).

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "graphics2d.hpp"
#include "sequence/error.hpp"
#include "ui_presentation_bridge.hpp"

namespace nova::ui_presentation {

// Maximum nested ScopedRmlUiPresentationRenderFrame depth supported by the host stack.
inline constexpr uint32_t kMaxPresentationRenderScopeDepth = 4u;

// Registers the private <nova-view> custom leaf element instancer with RmlUi's Factory.
// Call after UiSystem::Initialize() and before loading documents containing <nova-view>.
[[nodiscard]] Result<void> RegisterNovaViewRmlUiElement() noexcept;

// Clears active element callback state (safe to call before UiSystem::Shutdown()).
// Call only when no ScopedRmlUiPresentationRenderFrame is live on the current stack.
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

    [[nodiscard]] constexpr uint32_t SafeRenderedKeyCount() const noexcept {
        return renderedKeyCount <= kMaxSlotsPerDocument ? renderedKeyCount : kMaxSlotsPerDocument;
    }
    [[nodiscard]] constexpr const ui::UiFixedText<64>* TryRenderedViewKey(uint32_t index) const noexcept {
        return index < SafeRenderedKeyCount() ? renderedViewKeys.TryGet(index) : nullptr;
    }
    [[nodiscard]] constexpr bool TryRenderedItemCounts(uint32_t index, uint64_t& outBefore,
                                                       uint64_t& outAfter) const noexcept {
        if (index >= SafeRenderedKeyCount()) {
            return false;
        }
        outBefore = renderedGraphics2DItemCountBefore[index];
        outAfter = renderedGraphics2DItemCountAfter[index];
        return true;
    }
    [[nodiscard]] constexpr Span<const ui::UiFixedText<64>> RenderedViewKeysSpan() const noexcept {
        return Span<const ui::UiFixedText<64>>(renderedViewKeys.Data(), SafeRenderedKeyCount());
    }
    constexpr void Reset() noexcept { *this = RmlUiNovaViewRenderTrace{}; }
};

[[nodiscard]] RmlUiNovaViewRenderTrace GetLastNovaViewRenderTrace() noexcept;
void ResetNovaViewRenderTrace() noexcept;

// Per-window binding associating an RmlUi windowId with a mounted DocumentTableIdentity.
// An empty windowId acts as a fallback ONLY for windows without an explicit binding.
// Borrowed windowId storage must outlive any ScopedRmlUiPresentationRenderFrame using it.
struct WindowDocumentBinding {
    StringView windowId{};
    DocumentTableIdentity identity{};

    [[nodiscard]] constexpr bool IsValid() const noexcept { return identity.IsValid(); }
    [[nodiscard]] constexpr bool IsFallback() const noexcept { return windowId.IsEmpty(); }
    [[nodiscard]] constexpr bool MatchesWindow(StringView candidateWindowId) const noexcept {
        return !windowId.IsEmpty() && !candidateWindowId.IsEmpty() && windowId == candidateWindowId;
    }
};

// Pre-flight guards against null bridge, stale/unmounted document identities, capacity
// overflow, or ambiguous duplicate window bindings before installing a render scope.
[[nodiscard]] inline bool CanBindPresentationRenderFrame(const UiPresentationBridge* bridge,
                                                         const DocumentTableIdentity& identity) noexcept {
    return bridge != nullptr && identity.IsValid() && bridge->IsDocumentMounted(identity);
}

[[nodiscard]] inline bool CanBindPresentationRenderFrame(const UiPresentationBridge* bridge,
                                                         Span<const WindowDocumentBinding> bindings) noexcept {
    if (bridge == nullptr || bindings.Data() == nullptr || bindings.IsEmpty() || bindings.Size() > kMaxDocuments) {
        return false;
    }
    bool sawFallback = false;
    for (size_t i = 0u; i < bindings.Size(); ++i) {
        const WindowDocumentBinding& entry = bindings[i];
        if (!entry.identity.IsValid() || !bridge->IsDocumentMounted(entry.identity)) {
            return false;
        }
        if (entry.windowId.IsEmpty()) {
            if (sawFallback) {
                return false;
            }
            sawFallback = true;
            continue;
        }
        for (size_t j = 0u; j < i; ++j) {
            if (!bindings[j].windowId.IsEmpty() && bindings[j].windowId == entry.windowId) {
                return false;
            }
        }
    }
    return true;
}

// RAII scope that installs the active UiPresentationBridge & document table identity
// around UiSystem::RenderContext(ctx, graphics2D), matching rmlui.md §4.
// Strictly non-copyable, non-movable, and stack-ordered (LIFO). Check IsActive() when
// nesting scopes to detect depth exhaustion beyond kMaxPresentationRenderScopeDepth.
class ScopedRmlUiPresentationRenderFrame {
public:
    ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge, const DocumentTableIdentity& identity,
                                       render::Graphics2D* graphics2D, float dpr = 1.0f) noexcept;
    ScopedRmlUiPresentationRenderFrame(UiPresentationBridge* bridge, Span<const WindowDocumentBinding> bindings,
                                       render::Graphics2D* graphics2D, float dpr = 1.0f) noexcept;
    ~ScopedRmlUiPresentationRenderFrame() noexcept;

    ScopedRmlUiPresentationRenderFrame(const ScopedRmlUiPresentationRenderFrame&) = delete;
    ScopedRmlUiPresentationRenderFrame& operator=(const ScopedRmlUiPresentationRenderFrame&) = delete;
    ScopedRmlUiPresentationRenderFrame(ScopedRmlUiPresentationRenderFrame&&) = delete;
    ScopedRmlUiPresentationRenderFrame& operator=(ScopedRmlUiPresentationRenderFrame&&) = delete;

    [[nodiscard]] bool IsActive() const noexcept { return m_active; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_active; }

private:
    bool m_active = false;
};

static_assert(std::is_trivially_copyable_v<RmlUiNovaViewRenderTrace>,
              "RmlUiNovaViewRenderTrace must remain trivially copyable");
static_assert(std::is_trivially_copyable_v<WindowDocumentBinding>,
              "WindowDocumentBinding must remain trivially copyable");
static_assert(!std::is_copy_constructible_v<ScopedRmlUiPresentationRenderFrame>,
              "ScopedRmlUiPresentationRenderFrame must be non-copyable");
static_assert(!std::is_copy_assignable_v<ScopedRmlUiPresentationRenderFrame>,
              "ScopedRmlUiPresentationRenderFrame must be non-copy-assignable");
static_assert(!std::is_move_constructible_v<ScopedRmlUiPresentationRenderFrame>,
              "ScopedRmlUiPresentationRenderFrame must be non-movable");
static_assert(!std::is_move_assignable_v<ScopedRmlUiPresentationRenderFrame>,
              "ScopedRmlUiPresentationRenderFrame must be non-move-assignable");
static_assert(std::is_nothrow_destructible_v<ScopedRmlUiPresentationRenderFrame>,
              "ScopedRmlUiPresentationRenderFrame destructor must be noexcept");
static_assert(sizeof(ScopedRmlUiPresentationRenderFrame) == sizeof(bool),
              "ScopedRmlUiPresentationRenderFrame layout must remain ABI-compatible with m_active");

} // namespace nova::ui_presentation
